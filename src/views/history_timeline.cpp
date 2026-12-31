#include "views/history_timeline.h"

#include "views/history_actions.h"
#include "views/page_parts.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum class AncCol : int { Process, Pid, Started, State, How };

constexpr float kCaptionHeight = 30.f;
// The row key of an ancestor nothing is recorded about. There is at most one in a chain, at its
// top, and 0 is the number of no record (it is how a record says that it has no parent).
constexpr u64 kUnrecordedKey = 0;

std::wstring stateText(const AncestryStep& step, const LocalDay& today) {
    const ProcRecord& r = step.rec;
    std::wstring s = !r.isEnded()     ? std::wstring(L"Running")
                     : r.endNotSeen() ? std::wstring(L"Exited (not seen when)")
                                      : L"Exited " + timeText(r.end, today);
    if (step.goneBeforeChildEnded) s += L", before what it started";
    return s;
}

std::wstring chainAsText(const std::vector<AncestryStep>& steps) {
    std::wstring s;
    for (size_t i = 0; i < steps.size(); ++i) {
        const ProcRecord& r = steps[i].rec;
        s += std::wstring(i * 2, L' ');
        s += steps[i].recorded ? format(L"%s (%u)  %s", r.name.c_str(), r.pid, r.origin.detail.c_str())
                               : format(L"process %u (not recorded)", r.pid);
        s += L"\r\n";
    }
    return s;
}

// The pane would look the same.
bool sameChain(const std::vector<AncestryStep>& a, const std::vector<AncestryStep>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const AncestryStep& x, const AncestryStep& y) {
        return x.recorded == y.recorded && x.goneBeforeChildEnded == y.goneBeforeChildEnded && x.rec.id == y.rec.id &&
               x.rec.pid == y.rec.pid && x.rec.start == y.rec.start && x.rec.endKind == y.rec.endKind &&
               x.rec.end == y.rec.end && x.rec.name == y.rec.name && x.rec.path == y.rec.path &&
               x.rec.creatorPid == y.rec.creatorPid && x.rec.commandLine == y.rec.commandLine &&
               x.rec.origin.detail == y.rec.origin.detail && x.rec.origin.target == y.rec.origin.target;
    });
}

}   // namespace

struct HistoryTimeline::Built {
    HistoryList list;
    u64 revision = 0;
    u64 chainOf = 0;                   // the record that was selected when the list was asked for ...
    std::vector<AncestryStep> chain;   // ... and where it came from
    ProcessHistory::Status status;
    ProcessHistory::Config config;
};

// ================================================================ construction
HistoryTimeline::HistoryTimeline(const PageContext& cx, Host host)
    : cx_(cx), host_(std::move(host)), lane_(cx.work.lane(L"" TW_PRODUCT_NAME L" timeline")) {
    buildTable();
    pane_ = std::make_unique<BottomPane>(*this, cx_.settings, setting::historyPaneHeight);
    buildChain();
    readClock();
}

void HistoryTimeline::buildTable() {
    table_ = add<Table>();
    table_->scriptId = L"history.table";
    table_->accessName = L"Process history";
    auto col = [](HistCol id, const wchar_t* title, float width, Align align = Align::Left, bool descFirst = false) {
        return gridColumn((int)id, title, width, align, descFirst);
    };
    table_->setColumns({col(HistCol::Started, L"Started", 150, Align::Left, true),
                        col(HistCol::Process, L"Process", 190), col(HistCol::Pid, L"PID", 66, Align::Right),
                        col(HistCol::Lived, L"Lived", 110, Align::Right, true),
                        col(HistCol::Exit, L"Exit code", 90, Align::Right), col(HistCol::Origin, L"Started by", 250),
                        col(HistCol::Parent, L"Parent", 170), col(HistCol::User, L"User", 150),
                        col(HistCol::Integrity, L"Integrity", 86), col(HistCol::Signer, L"Signer", 170),
                        col(HistCol::Command, L"Command line", 420)});
    if (TableColumn* c = table_->column((int)HistCol::Process)) c->canHide = false;
    table_->flexColumnId = (int)HistCol::Command;
    table_->typeAhead = false;
    table_->sortColumn = (int)HistCol::Started;
    table_->sortDescending = true;
    table_->setRowHeight(cx_.options.rowHeight());
    table_->emptyText = L"No processes recorded yet";
    if (const std::wstring saved = cx_.settings.get(setting::historyColumns); !saved.empty()) table_->loadLayout(saved);
    table_->onLayoutChanged = [this] {
        saveLayout();
    };
    table_->setModel(this);
}

void HistoryTimeline::buildChain() {
    auto col = [](AncCol id, const wchar_t* title, float width, Align align = Align::Left) {
        TableColumn c = gridColumn((int)id, title, width, align);
        c.sortable = false;   // the order is the chain
        return c;
    };
    chain_ = add<Grid>(gridHost(cx_));
    chain_->nameList(L"history.chain.table", L"Where it came from");
    chain_->setColumns({col(AncCol::Process, L"Who started whom", 300), col(AncCol::Pid, L"PID", 66, Align::Right),
                        col(AncCol::Started, L"Started", 150), col(AncCol::State, L"Now", 250),
                        col(AncCol::How, L"How it was started", 520)});
    chain_->stretchColumn((int)AncCol::How);
    chain_->setEmptyText(L"Select a process to see where it came from");
    chain_->table->treeColumnId = (int)AncCol::Process;
    chain_->table->typeAhead = false;
    chain_->table->multiSelect = false;
    chain_->onTooltip = [this](const GridRow& row, int column) {
        return row.data < steps_.size() && (AncCol)column == AncCol::How ? steps_[(size_t)row.data].rec.origin.detail
                                                                         : std::wstring();
    };
    chain_->onActivate = [this](const GridRow& row) {
        if (row.data < steps_.size() && steps_[(size_t)row.data].recorded) showRecord(steps_[(size_t)row.data].rec.id);
    };
    chain_->onContext = [this](const GridRow* row, int, Point pos) {
        chainMenu(row, pos);
    };
    chain_->onChar = [this](wchar_t ch) {
        return typeToFilter(cx_, ch);
    };
}

void HistoryTimeline::saveLayout() {
    cx_.settings.set(setting::historyColumns, table_->saveLayout());
}

// ================================================================ the list
void HistoryTimeline::readClock() {
    now_ = nowFileTime();
    if (!today_.holds(now_)) today_ = localDayOf(now_);
}

void HistoryTimeline::onSample() {
    readClock();
    // The list is made anew when a record changed; the "Lived" column of running processes counts
    // on by itself, since cells are formatted when they are drawn.
    if (cx_.history.revision() != shownRevision_)
        refresh();
    else
        invalidate();
}

void HistoryTimeline::setFilter(const std::wstring& text) {
    if (text == filterText_) return;
    filterText_ = text;
    refresh();
}

void HistoryTimeline::setShortLivedOnly(bool on) {
    if (on == shortOnly_) return;
    shortOnly_ = on;
    refresh();
    host_.changed();
}

void HistoryTimeline::refresh() {
    ++wanted_;
    if (!building_) build();
}

// Filters and sorts the records off the UI thread (they are shared, not copied), and looks up where
// the selected process came from while it is at it.
void HistoryTimeline::build() {
    HistoryOrder order;
    if (table_->sortColumn >= 0) order.column = (HistCol)table_->sortColumn;   // (no column: the order they started in)
    order.descending = table_->sortDescending;
    const u64 number = wanted_;
    const ProcessHistory& recorded = cx_.history;
    auto work = [&history = recorded, filter = TimelineFilter(filterText_), shortOnly = shortOnly_, order,
                 selected = selectedId()] {
        Built b;
        b.revision = history.revision();   // (read first: what changes from here on is seen next time)
        b.list = listHistory(history.snapshotRecords(), filter, shortOnly, order, nowFileTime());
        b.chainOf = selected;
        if (selected) b.chain = history.ancestry(selected);
        b.status = history.status();
        b.config = history.config();
        return b;
    };
    cx_.work.run(*lane_, alive_, std::move(work), [this, number](Built* b) {
        building_ = false;
        if (b) adopt(*b, number);
        if (wanted_ != number && !building_) build();
    });
    building_ = true;
}

void HistoryTimeline::adopt(Built& b, u64 number) {
    list_ = std::move(b.list);
    shownRevision_ = b.revision;
    status_ = std::move(b.status);
    folder_ = std::move(b.config.dir);
    wantsFiles_ = b.config.keepOnDisk;
    keepDays_ = b.config.keepDays;
    readClock();
    table_->dataChanged();
    if (pendingSelect_ && number >= pendingFrom_) {
        const u64 id = std::exchange(pendingSelect_, 0);
        if (list_.rowOfId.count(id))
            table_->selectKey(id);
        else if (Window* w = window())
            w->toast(L"That process is not in the history any more", true);
    }
    const u64 selected = selectedId();
    if (selected && selected == b.chainOf && !chainBusy_) {
        chainWanted_ = selected;
        showChain(std::move(b.chain));
    }
    syncPane();
    host_.changed();
    invalidate();
}

int HistoryTimeline::rowOfKey(u64 key) const {
    auto it = list_.rowOfId.find(key);
    return it == list_.rowOfId.end() ? -1 : it->second;
}

void HistoryTimeline::showRecord(u64 id) {
    if (list_.rowOfId.count(id)) {
        table_->selectKey(id);
        return;
    }
    if (shortOnly_) {
        shortOnly_ = false;
        host_.changed();
    }
    if (!filterText_.empty()) {
        filterText_.clear();
        host_.setFilterBox(L"");
    }
    refresh();
    pendingSelect_ = id;
    pendingFrom_ = wanted_;
}

std::wstring HistoryTimeline::summary() const {
    const std::wstring all = fmtCount(total());
    std::wstring s = listed() == total() ? format(L"%s processes", all.c_str())
                                         : format(L"%s of %s", fmtCount(listed()).c_str(), all.c_str());
    if (const u64 parent = TimelineFilter(filterText_).parent())
        if (const ProcRecord* r = list_.find(parent))
            s += format(L"   \u2022   started by %s (%u)", r->name.c_str(), r->pid);
    if (cx_.history.exactCapture()) s += L"   \u2022   every start is seen";
    if (notSaved()) s += L"   \u2022   kept only while Task Warden runs";
    if (saving_) s += L"   \u2022   saving\u2026";
    return s;
}

std::wstring HistoryTimeline::whereKept() const {
    std::wstring s;
    if (status_.saving) {
        s = L"The history is kept in:\n\n" + folder_ + L"\n\n";
        s += keepDays_ ? format(L"Kept for %u day%s.", keepDays_, keepDays_ == 1 ? L"" : L"s")
                       : std::wstring(L"Kept until the history is cleared.");
    } else {
        s = L"The history is kept in memory only.\n\n";
        if (status_.otherWriter && status_.problem.empty())
            s += L"Another copy of Task Warden is writing to the same folder.";
        else if (!status_.problem.empty())
            s += status_.problem;
        else if (cx_.run.rescueChild)
            s += L"Nothing is written on the rescue screen.";
        else if (!wantsFiles_)
            s += L"Settings > Process history > Keep on disk turns the files on.";
        else if (folder_.empty())
            s += L"Windows did not name a folder to keep it in.";
        else
            s += L"The files in " + folder_ + L" have not been opened yet.";
    }
    if (cx_.run.elevated)
        s += L"\n\nCopies running as administrator keep a history of their own, which only administrators can open.";
    if (status_.saving && !status_.problem.empty()) s += L"\n\n" + status_.problem;
    return s;
}

// ================================================================ drawing
void HistoryTimeline::layout() {
    table_->setRowHeight(cx_.options.rowHeight());
    Rect r = bounds;
    caption_ = Rect{};
    chain_->setVisible(paneOpen_);
    if (paneOpen_) {
        Rect bottom = pane_->place(r);
        caption_ = bottom.takeTop(kCaptionHeight);
        chain_->setBounds(bottom);
    } else {
        pane_->hide();
    }
    table_->setBounds(r);
}

void HistoryTimeline::paint(Canvas& c) {
    if (!caption_.empty()) {
        const Theme& t = c.theme();
        c.fill(caption_, t.surface);
        c.text(captionText_, caption_.inset(12, 0), captionWarns_ ? t.warning : t.text2, Font::Body);
    }
    paintChildren(c);
}

void HistoryTimeline::cell(int row, int columnId, TableCell& out) const {
    const ProcRecord& r = list_.row(row);
    Window* w = window();
    const Theme& t = w ? w->theme() : Theme::darkTheme();
    auto colour = [&](Color c) {
        out.hasColor = true;
        out.color = c;
    };
    switch ((HistCol)columnId) {
        case HistCol::Started:
            out.text = timeText(r.start, today_);
            out.font = Font::Mono;
            break;
        case HistCol::Process:
            out.text = r.name;
            if (!r.path.empty()) out.image = cx_.files.icon(r.path);
            if (r.creatorPid) out.badge(icon::Warning, t.warning);   // its recorded parent did not create it
            if (r.fromBoot) out.badge(icon::Startup, t.text3);       // read from the boot-time trace
            break;
        case HistCol::Pid: out.text = std::to_wstring(r.pid); break;
        case HistCol::Lived:
            out.text = livedText(r, std::max(now_, r.start));
            if (!r.isEnded()) colour(t.good);
            break;
        case HistCol::Exit:
            out.text = exitText(r);
            if (r.hasExitCode && r.exitCode == 0)
                out.dim = true;
            else if (r.hasExitCode)
                colour(t.warning);
            break;
        case HistCol::Origin:
            out.text = originLabel(r.origin);
            if (r.origin.kind == OriginKind::Unknown) out.dim = true;
            break;
        case HistCol::Parent:
            out.text = list_.parentText(r);
            if (!r.parentId || !list_.find(r.parentId)) out.dim = true;
            break;
        case HistCol::User: out.text = r.user; break;
        case HistCol::Integrity:
            if (r.integrity != Integrity::Unknown) out.text = integrityName(r.integrity);
            break;
        case HistCol::Signer:
            out.text = signText(r);
            if (r.sign == SignState::Invalid)
                colour(t.critical);
            else if (r.sign == SignState::Unsigned)
                colour(t.warning);
            else if (r.sign == SignState::Error)
                out.dim = true;
            break;
        case HistCol::Command: out.text = commandText(r); break;
    }
}

std::wstring HistoryTimeline::cellTooltip(int row, int columnId) const {
    const ProcRecord& r = list_.row(row);
    switch ((HistCol)columnId) {
        case HistCol::Started:
            return historyTime(r.start, true) + (r.exact
                                                     ? L"\nReported by the kernel"
                                                     : L"\nFound at a sample: it may have started a little earlier");
        case HistCol::Process: {
            std::wstring s = r.path;
            if (r.creatorPid)
                s += L"\nCreated by " + creatorText(r) + format(L", not by its recorded parent (%u)", r.ppid);
            if (r.fromBoot) s += L"\nRead from the boot-time trace";
            if (!r.sha256.empty()) s += L"\nSHA-256: " + r.sha256;
            return s;
        }
        case HistCol::Lived:
            if (r.endKind == EndKind::Approximate) return L"Approximate: its end was noticed at a sample";
            return {};
        case HistCol::Origin: return r.origin.detail;
        case HistCol::Command: return r.commandLine;
        default: return {};
    }
}

bool HistoryTimeline::charTyped(wchar_t ch) {
    return typeToFilter(cx_, ch);
}

// ================================================================ actions
void HistoryTimeline::activate(int row) {
    Window* w = window();
    if (w && row >= 0 && row < rowCount()) showMessage(*w, L"Process", describeRecord(list_.row(row), nowFileTime()));
}

void HistoryTimeline::contextMenu(int row, int, Point pos) {
    Window* w = window();
    if (!w) return;
    Menu m;
    if (row >= 0 && row < rowCount()) {
        // Every item is about this record, wherever it is in the list by the time one is chosen.
        const SharedRecord rec = list_.sharedRow(row);
        const ProcRecord& r = *rec;
        auto filterBy = [this](const std::wstring& text) {
            return [this, text] {
                host_.setFilterBox(text);
                setFilter(text);
            };
        };
        m.add(L"Properties", [w, rec] {
             showMessage(*w, L"Process", describeRecord(*rec, nowFileTime()));
         }).makeDefault();
        m.add(L"Go to process", [this, rec] { goToRecorded(cx_, *rec); }).enable(isStillRunning(cx_, r));
        m.sep();
        m.add(format(L"Show only %s", r.name.c_str()), filterBy(TimelineFilter::forProgram(r.name, L"")))
            .enable(!r.name.empty());
        m.add(L"Show what it started", filterBy(TimelineFilter::forChildrenOf(r.id)));
        if (r.parentId)
            m.add(L"Go to its parent", [this, id = r.parentId] {
                 showRecord(id);
             }).enable(list_.find(r.parentId) != nullptr);
        m.sep();
        m.add(L"Open file location", [this, rec] { openLocation(cx_, rec->path); }).enable(!r.path.empty());
        addWebSearch(cx_, m, L"Search online", rec->name);
        if (const std::wstring entry = originEntryText(r.origin); !entry.empty())
            m.add(L"Disable " + entry + L"\u2026",
                  [this, rec] { disableOrigin(cx_, rec->origin, rec->id, rec->name, alive_); });
        m.sep();
        m.add(L"Copy command line", [this, rec] {
             copyText(cx_, rec->commandLine, L"command line");
         }).enable(!r.commandLine.empty());
        m.add(L"Copy SHA-256", [this, rec] { copyText(cx_, rec->sha256, L"hash"); }).enable(!r.sha256.empty());
        m.add(L"Copy everything about it",
              [this, rec] { copyText(cx_, describeRecord(*rec, nowFileTime()), L"everything about it"); });
        m.add(L"Copy rows\tCtrl+C", [this] { table_->copySelection(); });
        m.sep();
    }
    m.add(L"Export as CSV\u2026\tCtrl+S", [this] { saveAs(false); }).enable(canSave());
    m.add(L"Export as JSON\u2026", [this] { saveAs(true); }).enable(canSave());
    popupWhileAlive(alive_, m, *w, pos);
}

void HistoryTimeline::saveAs(bool json) {
    if (!window() || !canSave()) return;
    const wchar_t* extension = json ? L"json" : L"csv";
    const SaveAs what{L"Export process history", datedFileName(L"process_history", extension),
                      json ? L"JSON files" : L"CSV files", extension};
    cx_.host.pickSaveFile(what, whileAlive(alive_, [this, json](const std::wstring& file) {
                              if (saving_) return;
                              std::vector<SharedRecord> records;
                              records.reserve(list_.view.size());
                              for (u32 i : list_.view)
                                  records.push_back(list_.all[i]);
                              const size_t count = records.size();
                              auto work = [file, json, records = std::move(records)] {
                                  return historyExport(file, json, records);
                              };
                              cx_.work.run(alive_, std::move(work), [this, count](std::wstring* error) {
                                  saving_ = false;
                                  host_.changed();
                                  Window* win = window();
                                  if (!win) return;
                                  if (!error)
                                      win->toast(std::wstring(L"The history was not exported: ") + kNoMeans, true);
                                  else if (!error->empty())
                                      win->toast(*error, true);
                                  else
                                      win->toast(format(L"Saved %s processes", fmtCount(count).c_str()));
                              });
                              saving_ = true;
                              host_.changed();
                          }));
}

// ================================================================ where it came from
u64 HistoryTimeline::selectedId() const {
    const int row = table_->focusRow();
    if (row < 0 || row >= (int)list_.view.size()) return 0;
    const u64 id = list_.row(row).id;
    return table_->isSelected(id) ? id : 0;
}

// The pane is open while a process is selected. What it shows is looked up again when another one
// is; that it changes along with its record is taken care of when the list is made anew.
void HistoryTimeline::syncPane() {
    const u64 id = selectedId();
    if ((id != 0) != paneOpen_) {
        paneOpen_ = id != 0;
        layout();
        invalidate();
    }
    if (id == chainWanted_) return;
    chainWanted_ = id;
    if (id)
        requestChain(id);
    else
        showChain({});
}

// The history is asked on another thread: it may be busy with a sample. One question at a time;
// when the answer is about a process that is not selected any more, the next one is asked.
void HistoryTimeline::requestChain(u64 id) {
    if (chainBusy_) return;
    cx_.work.run(
        *lane_, alive_, [id, &history = cx_.history] { return history.ancestry(id); },
        [this, id](std::vector<AncestryStep>* steps) {
            chainBusy_ = false;
            if (chainWanted_ == id) {
                if (steps) showChain(std::move(*steps));
            } else if (chainWanted_) {
                requestChain(chainWanted_);
            }
        });
    chainBusy_ = true;
}

// `steps`: as the history gives them, the process itself first.
void HistoryTimeline::showChain(std::vector<AncestryStep> steps) {
    std::reverse(steps.begin(), steps.end());
    if (sameChain(steps, steps_)) return;
    steps_ = std::move(steps);
    std::vector<GridRow> rows;
    rows.reserve(steps_.size());
    for (size_t i = 0; i < steps_.size(); ++i) {
        const AncestryStep& step = steps_[i];
        const ProcRecord& r = step.rec;
        GridRow g;
        g.key = step.recorded ? r.id : kUnrecordedKey;
        g.data = i;
        g.depth = (int)i;
        setCell(g, AncCol::Pid, std::to_wstring(r.pid));
        if (!step.recorded) {
            setCell(g, AncCol::Process, format(L"process %u", r.pid));
            setCell(g, AncCol::Started, historyTime(r.start, true));
            setCell(g, AncCol::State, L"Not recorded");
            setCell(g, AncCol::How, L"Exited before this history began");
            g.dim = true;
        } else {
            setCell(g, AncCol::Process, r.name);
            setCell(g, AncCol::Started, historyTime(r.start, true));
            setCell(g, AncCol::State, stateText(step, today_));
            setCell(g, AncCol::How, r.origin.detail);
            if (!r.path.empty()) g.image = cx_.files.icon(r.path);
            g.dim = r.isEnded() && i + 1 < steps_.size();
            // its recorded parent is not the process that created it
            if (r.creatorPid)
                g.style((int)AncCol::How).ink = Ink::Warning;
            else if (step.goneBeforeChildEnded)
                g.style((int)AncCol::State).ink = Ink::Warning;
        }
        rows.push_back(std::move(g));
    }
    chain_->setRows(std::move(rows));

    captionText_.clear();
    captionWarns_ = false;
    if (!steps_.empty()) {
        const ProcRecord& target = steps_.back().rec;
        const AncestryStep* parent = steps_.size() >= 2 ? &steps_[steps_.size() - 2] : nullptr;
        captionText_ = format(L"Where %s (%u) came from", target.name.c_str(), target.pid);
        captionWarns_ = target.creatorPid != 0;
        if (target.creatorPid)
            captionText_ += L"  \u2022  its recorded parent is not the process that created it";
        else if (parent && !parent->recorded)
            captionText_ += L"  \u2022  its parent had exited before this history began";
        else if (parent && parent->goneBeforeChildEnded)
            captionText_ += L"  \u2022  its parent has exited; the recorded parent is still shown";
    }
    invalidate();
}

void HistoryTimeline::chainMenu(const GridRow* row, Point pos) {
    Window* w = window();
    if (!w || !row || row->data >= steps_.size() || !steps_[(size_t)row->data].recorded) return;
    const SharedRecord rec = std::make_shared<const ProcRecord>(steps_[(size_t)row->data].rec);
    Menu m;
    m.add(L"Show in the timeline", [this, rec] { showRecord(rec->id); }).makeDefault();
    m.add(L"Go to process", [this, rec] { goToRecorded(cx_, *rec); }).enable(isStillRunning(cx_, *rec));
    m.add(L"Open file location", [this, rec] { openLocation(cx_, rec->path); }).enable(!rec->path.empty());
    if (const std::wstring entry = originEntryText(rec->origin); !entry.empty())
        m.add(L"Disable " + entry + L"\u2026",
              [this, rec] { disableOrigin(cx_, rec->origin, rec->id, rec->name, alive_); });
    m.sep();
    m.add(L"Copy command line", [this, rec] {
         copyText(cx_, rec->commandLine, L"command line");
     }).enable(!rec->commandLine.empty());
    m.add(L"Copy the chain", [this, text = chainAsText(steps_)] { copyText(cx_, text, L"the chain"); });
    popupWhileAlive(alive_, m, *w, pos);
}

}   // namespace app
