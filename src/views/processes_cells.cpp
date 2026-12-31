// Processes page: what the cells of the list show. Only asked for rows that are on the screen (or are
// being copied), so this may look things up; the list itself is made in views/proc_model.cpp.
#include <cmath>

#include "views/grid_util.h"
#include "views/proc_model.h"
#include "views/processes_view.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr size_t kGraphSamples = 60;      // of the history a graph cell shows
constexpr float kGraphHeadroom = 1.15f;   // its top is this much above the highest sample
constexpr float kLeastCpuTop = 10.f;      // percent
constexpr float kLeastMemoryTop = 1.f;    // MB
constexpr double kQuiet = 1.0;            // a rate or count per second below this is written in secondary ink
constexpr const wchar_t* kSeveral = L"(several)";

class FactsByProcess : public FileFactsSource {
public:
    explicit FactsByProcess(ProgramFiles& files) : files_(files) {}
    const FileFacts& facts(const ProcIdentity& id) override { return files_.facts(id.path, id.packageFullName); }

private:
    ProgramFiles& files_;
};

// One value for all the members of a group, or nothing in common.
template <class Get>
bool sameForAll(const ProcListModel& list, const std::vector<int>& members, Get get) {
    const ProcIdentity& first = *list.item(members[0]).row->id;
    return std::all_of(members.begin() + 1, members.end(),
                       [&](int m) { return get(*list.item(m).row->id) == get(first); });
}

// The user of at least one member is assumed: Windows would not say who runs it.
bool anyAssumed(const ProcListModel& list, const ProcListModel::Group& g) {
    return std::any_of(g.members.begin(), g.members.end(), [&](int m) { return list.item(m).row->id->userInferred; });
}

}   // namespace

std::unique_ptr<FileFactsSource> ProcessesPage::factsFrom(ProgramFiles& files) {
    return std::make_unique<FactsByProcess>(files);
}

const Theme& ProcessesPage::theme() const {
    static const Theme dark = Theme::darkTheme();
    const Window* w = window();
    return w ? w->theme() : dark;
}

void ProcessesPage::cell(int row, int column, TableCell& out) const {
    const ProcListModel::Row* r = list_->rowAt(row);
    const ProcColumn* c = procColumn(column);
    if (!r || !c) return;
    const ProcListModel::Item* it = list_->process(*r);
    if (!it) {
        groupCell(row, *c, out);
        return;
    }
    const ProcAgg* total = list_->totals(*r);
    if (total && c->sum && c->show != Show::Graph) {
        totalCell(*total, *c, out);
        return;
    }
    processCell(*it, *c, out);
    // An open parent shows its own figures. In the column the list is sorted by, the total of its
    // branch stands in front of that, because it is what explains where the row is.
    if (const std::wstring sum = branchTotalText(row, *c); !sum.empty()) out.total = L"\u03A3 " + sum;
}

// The total of an open branch as the column writes it, if this is the column the list is sorted by;
// empty: there is nothing to add to the row's own figure.
std::wstring ProcessesPage::branchTotalText(int row, const ProcColumn& column) const {
    if (columnId(column.id) != table_->sortColumn || !column.sum || column.show == Show::Graph) return {};
    const ProcListModel::Row* r = list_->rowAt(row);
    const ProcAgg* branch = r ? list_->branchTotal(*r) : nullptr;
    if (!branch || (column.show == Show::TracedRate && !list_->process(*r)->row->hasTraceIo)) return {};
    TableCell written;
    totalCell(*branch, column, written);
    return written.text;
}

// A figure the way its column writes it, with the wash that goes with it. The figure may be the sum
// over a group. Rates come from counters that start again with their process, and from intervals
// that can be very short: what is not a sensible figure is shown as zero.
void ProcessesPage::figureCell(const ProcColumn& column, double value, TableCell& out) const {
    const double v = std::isfinite(value) && value > 0 ? value : 0.0;
    switch (column.show) {
        case Show::Plain: out.text = format(L"%lld", std::isfinite(value) ? (i64)value : 0ll); break;
        case Show::Count: out.text = fmtCount((u64)v); break;
        case Show::CountOrBlank:
            if (v > 0) out.text = fmtCount((u64)v);
            break;
        case Show::PerSecond:
            out.text = fmtCount((u64)v);
            out.dim = v < kQuiet;
            break;
        case Show::Percent:
            out.text = fmtPct((float)v);
            out.dim = v < kNoticeablePct;
            break;
        case Show::Bytes: out.text = fmtBytes((u64)v); break;
        case Show::BytesOrBlank:
            if (v > 0) out.text = fmtBytes((u64)v);
            break;
        case Show::Rate:
        case Show::TracedRate:
            out.text = fmtRate(v);
            out.dim = v < kQuiet;
            break;
        case Show::CpuTime: out.text = fmtCpuTime((u64)v); break;
        case Show::Text:
        case Show::Graph: break;
    }
    switch (column.heat) {
        case Heat::Cpu: out.heat = cpuHeat((float)v); break;
        case Heat::Gpu: out.heat = gpuHeat((float)v); break;
        case Heat::Rate: out.heat = rateHeat(v); break;
        case Heat::Memory: {
            const auto& snap = list_->snapshot();
            out.heat = memoryHeat((u64)v, snap ? snap->sys.mem.total : 0);
            break;
        }
        case Heat::None: break;
    }
}

void ProcessesPage::totalCell(const ProcAgg& total, const ProcColumn& column, TableCell& out) const {
    if (column.sum && column.show != Show::Graph) figureCell(column, column.sum(total), out);
}

// A row for several processes: their sums, and of everything else what they have in common.
void ProcessesPage::groupCell(int row, const ProcColumn& column, TableCell& out) const {
    const ProcListModel::Row& r = *list_->rowAt(row);
    const ProcListModel::Group& g = list_->group(r);
    if (column.id == ProcCol::Name) out.text = g.label;
    if (r.kind == ProcListModel::RowKind::Section) {
        if (column.id == ProcCol::Name) return;
        totalCell(g.total, column, out);
        out.heat = -1;
        out.font = Font::BodyBold;
        return;
    }
    // Programs of one name need not be one program, nor run as one user: a value is shown only
    // when it is true for every one of them.
    const ProcIdentity& first = *list_->item(g.members[0]).row->id;
    const auto shared = [&](bool all, const std::wstring& text) {
        out.text = all ? text : kSeveral;
        out.dim = !all;
    };
    switch (column.id) {
        case ProcCol::Name: {
            const bool one =
                sameForAll(*list_, g.members, [](const ProcIdentity& id) -> const std::wstring& { return id.path; });
            out.image = one ? cx_.files.icon(first.path, first.packageFullName) : cx_.files.icon(L"");
            break;
        }
        case ProcCol::User:
            shared(sameForAll(*list_, g.members, [](const ProcIdentity& id) { return userLabel(id); }), first.user);
            if (anyAssumed(*list_, g)) out.dim = true;   // (see the tooltip)
            break;
        case ProcCol::Description:
            shared(sameForAll(*list_, g.members, [&](const ProcIdentity& id) { return files_->facts(id).description; }),
                   files_->facts(first).description);
            break;
        default: totalCell(g.total, column, out); break;
    }
}

void ProcessesPage::processCell(const ListedProcess& it, const ProcColumn& column, TableCell& out) const {
    const ProcRow& p = *it.row;
    const ProcIdentity& id = *p.id;
    const auto& snap = list_->snapshot();
    switch (column.id) {
        case ProcCol::Name: nameCell(it, out); return;
        case ProcCol::Status: statusCell(it, out); return;
        case ProcCol::Signer: signerCell(id, out); return;
        case ProcCol::CpuGraph:
        case ProcCol::MemGraph: graphCell(p, column, out); return;
        case ProcCol::StartTime: out.text = fmtFileTime(id.createTime); return;
        case ProcCol::RunTime:
            if (id.createTime && snap) out.text = fmtDurationShort(ageSeconds(id, snap->time));
            return;
        case ProcCol::Services:
            if (p.services) out.text = joined(*p.services);
            return;
        case ProcCol::Pid:
            if (id.pid == kPidInterrupts) return;   // (not a process: the number is made up)
            break;
        case ProcCol::Parent:
            if (!id.ppid) return;
            break;
        case ProcCol::Elevated: out.dim = !(p.flags & PF_Elevated); break;
        case ProcCol::User: out.dim = id.userInferred; break;   // (see the tooltip)
        default: break;
    }
    if (column.show == Show::TracedRate && !p.hasTraceIo) {
        out.text = L"\u2014";
        out.dim = true;
        return;
    }
    if (column.text) {
        static const FileFacts none;
        out.text = column.text(p, column.fromFile ? files_->facts(id) : none);
    } else if (column.number) {
        figureCell(column, column.number(it), out);
        if (id.pid == kPidIdle && column.id == ProcCol::Cpu) out.heat = -1;   // time nobody used is nothing to look at
    }
}

void ProcessesPage::nameCell(const ListedProcess& it, TableCell& out) const {
    const Theme& t = theme();
    const ProcIdentity& id = *it.row->id;
    const u32 flags = it.row->flags;
    out.text = id.name;
    if (id.pid == kPidIdle || id.pid == kPidInterrupts) {
        out.glyph = icon::Cpu;
        out.glyphColor = t.text2;
    } else {
        out.image = cx_.files.icon(id.path, id.packageFullName);
    }
    if (flags & PF_NotResponding) out.badge(icon::WarningFilled, t.critical);
    if (flags & PF_Suspended) out.badge(icon::Pause, t.text2);
    if (flags & PF_Efficiency) out.badge(icon::Leaf, t.good);
    if ((flags & PF_Elevated) && !(flags & PF_SystemUser)) out.badge(icon::Shield, t.accent);
}

void ProcessesPage::statusCell(const ListedProcess& it, TableCell& out) const {
    const ProcRow& p = *it.row;
    const ProcStatus status = statusOf(it);
    switch (status) {
        case ProcStatus::Exited:
            if (!p.hasExitCode)
                out.text = L"Exited";
            else
                out.text = p.exitCode > 0xFFFF ? format(L"Exited (0x%08X)", p.exitCode)
                                               : format(L"Exited (code %u)", p.exitCode);
            break;
        case ProcStatus::NotResponding: out.text = L"Not responding"; break;
        case ProcStatus::Suspended: out.text = L"Suspended"; break;
        case ProcStatus::Efficiency: out.text = L"Efficiency mode"; break;
        case ProcStatus::New: out.text = L"New"; break;
        case ProcStatus::None: break;
    }
    const bool bad = status == ProcStatus::Exited || status == ProcStatus::NotResponding;
    if (bad || status == ProcStatus::New) {
        out.hasColor = true;
        out.color = bad ? theme().critical : theme().good;
    } else {
        out.dim = true;
    }
}

void ProcessesPage::signerCell(const ProcIdentity& id, TableCell& out) const {
    if (id.path.empty()) return;
    if (!cx_.options.verifySignatures) {
        out.text = L"(verification off)";
        out.dim = true;
        return;
    }
    cx_.files.requestSignature(id.path, id.packageFullName);
    const Theme& t = theme();
    const FileFacts& file = files_->facts(id);
    out.text = signatureText(file);
    switch (file.sign) {
        case SignState::Valid: out.badge(icon::Accept, t.good); break;
        case SignState::Unsigned: out.badge(icon::Warning, t.warning); break;
        case SignState::Invalid:
            out.text += file.signer;
            out.badge(icon::ErrorBadge, t.critical);
            break;
        default: out.dim = true; break;
    }
}

void ProcessesPage::graphCell(const ProcRow& p, const ProcColumn& column, TableCell& out) const {
    const std::shared_ptr<const ProcSeries> h = cx_.series.proc(p.ref());
    if (!h) return;
    const bool cpu = column.id == ProcCol::CpuGraph;
    const Ring& ring = cpu ? h->cpu : h->mem;
    // A ring is in one piece only until it is full, and the table wants the samples in a row.
    const size_t n = std::min(ring.size(), kGraphSamples);
    spark_.resize(n);
    for (size_t i = 0; i < n; ++i)
        spark_[i] = ring.at(ring.size() - n + i);
    out.spark = spark_.data();
    out.sparkCount = (int)n;
    out.sparkMax = std::max(cpu ? kLeastCpuTop : kLeastMemoryTop, ring.maxOver(kGraphSamples) * kGraphHeadroom);
    out.sparkColor = theme().series[cpu ? Series::Blue : Series::Violet];
}

std::wstring ProcessesPage::cellTooltip(int row, int column) const {
    constexpr const wchar_t* kAssumed = L"from the program file: the process could not be asked";
    const ProcListModel::Row* r = list_->rowAt(row);
    if (!r) return {};
    if (r->kind == ProcListModel::RowKind::Section) {
        const ProcListModel::Group& g = list_->group(*r);
        return g.assumed ? format(L"The user of %d of these is assumed %s", g.assumed, kAssumed) : std::wstring();
    }
    const ProcListModel::Item* it = list_->process(*r);
    if (!it) {
        const ProcListModel::Group& g = list_->group(*r);
        if (column == columnId(ProcCol::User) && anyAssumed(*list_, g))
            return std::wstring(L"Assumed, at least for some of them, ") + kAssumed;
        return format(L"%d processes named %s \u2014 totals shown. Double-click or press \u2192 to expand.",
                      g.total.count, g.name.c_str());
    }
    const ProcRow& p = *it->row;
    const ProcAgg* total = list_->totals(*r);
    const ProcColumn* c = procColumn(column);
    if (!c) return {};
    if (c->id == ProcCol::Name) {
        std::wstring tip = p.id->commandLine.empty() ? p.id->path : p.id->commandLine;
        if (const std::wstring& description = files_->facts(*p.id).description; !description.empty())
            tip = description + L"\n" + tip;
        if (p.windowTitle) tip += L"\nWindow: " + *p.windowTitle;
        if (p.services) tip += L"\nServices: " + joined(*p.services);
        if (total) tip += format(L"\nTotals include its %d descendants (collapsed).", total->count - 1);
        if (p.flags & PF_NoAccess) tip += L"\nLimited information: restart as administrator for full details.";
        return tip;
    }
    if (c->id == ProcCol::User && p.id->userInferred) return userLabel(*p.id) + L"  (assumed " + kAssumed + L")";
    if (const std::wstring sum = branchTotalText(row, *c); !sum.empty()) {
        TableCell own;
        processCell(*it, *c, own);
        const int started = list_->branchTotal(*r)->count - 1;
        return p.id->name + L" alone: " + (own.text.empty() ? std::wstring(L"nothing") : own.text) +
               format(L"\nWith the %d process%s it started: ", started, started == 1 ? L"" : L"es") + sum;
    }
    if (total && c->sum && c->show != Show::Graph)
        return format(L"Total for %s and its %d descendants", p.id->name.c_str(), total->count - 1);
    return {};
}

}   // namespace app
