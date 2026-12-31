#include "views/history_mothers.h"

#include <limits>

#include "ui/widget_window.h"
#include "views/history_actions.h"
#include "views/history_list.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum class MomCol : int { Program, Kind, Runs, Life, Children, StartedBy, LastSeen, Path };

constexpr size_t kChildrenNamed = 6;   // in one cell; the rest is counted

std::wstring childrenText(const MotherGroup& g) {
    std::wstring s;
    for (size_t k = 0; k < g.children.size() && k < kChildrenNamed; ++k)
        s += format(L"%s%s \u00D7%u", k ? L", " : L"", g.children[k].first.c_str(), g.children[k].second);
    if (g.children.size() > kChildrenNamed) s += format(L", and %zu more", g.children.size() - kChildrenNamed);
    return s;
}

// What would start it again is known by name: a service, a task, a startup entry, a broker.
bool restarterNamed(const MotherGroup& g) {
    return g.restartedBy.kind != OriginKind::Unknown && g.restartedBy.kind != OriginKind::Parent;
}

std::wstring restartedByText(const MotherGroup& g) {
    if (restarterNamed(g))
        return originKindName(g.restartedBy.kind) +
               (g.restartedBy.name.empty() ? std::wstring() : L": " + g.restartedBy.name);
    if (g.restartChain.empty()) return L"Not recorded";
    return L"No startup entry, task or service found: " + g.restartChain;
}

GridRow rowOf(const MotherGroup& g, size_t position, ProgramFiles& files) {
    GridRow r;
    r.key = textKey((g.exits ? L"x|" : L"s|") + (g.path.empty() ? g.name : g.path));
    r.data = position;
    if (!g.path.empty()) r.image = files.icon(g.path);
    setCell(r, MomCol::Program, g.name);
    setCell(r, MomCol::Kind, g.exits ? L"Starts others and exits" : L"Stays, launches short-lived ones");
    setCell(r, MomCol::Runs, std::to_wstring(g.runs));
    setCell(r, MomCol::Life, g.exits ? historyDuration(g.typicalLifeSeconds) : std::wstring(L"stays"));
    setCell(r, MomCol::Children, childrenText(g));
    setCell(r, MomCol::StartedBy, restartedByText(g));
    setCell(r, MomCol::LastSeen, historyTime(g.lastSeen, true));
    setCell(r, MomCol::Path, g.path);
    r.num((size_t)MomCol::Runs, g.runs);
    // "stays" is longer than any time
    r.num((size_t)MomCol::Life, g.exits ? g.typicalLifeSeconds : std::numeric_limits<double>::infinity());
    r.num((size_t)MomCol::LastSeen, (double)g.lastSeen);
    if (!restarterNamed(g)) r.style((int)MomCol::StartedBy).ink = Ink::Faint;
    return r;
}

}   // namespace

HistoryMothers::HistoryMothers(const PageContext& cx, Host host)
    : cx_(cx), host_(std::move(host)), lane_(cx.work.lane(L"" TW_PRODUCT_NAME L" mothers")) {
    auto col = [](MomCol id, const wchar_t* title, float width, Align align = Align::Left, bool descFirst = false) {
        return gridColumn((int)id, title, width, align, descFirst);
    };
    grid_ = add<Grid>(gridHost(cx_));
    grid_->nameList(L"history.mothers.table", L"Programs that start others");
    grid_->setColumns({col(MomCol::Program, L"Program", 210), col(MomCol::Kind, L"What it does", 200),
                       col(MomCol::Runs, L"Times", 70, Align::Right, true),
                       col(MomCol::Life, L"Lives for", 90, Align::Right), col(MomCol::Children, L"Starts", 300),
                       col(MomCol::StartedBy, L"Would be started again by", 290),
                       col(MomCol::LastSeen, L"Last seen", 150, Align::Left, true), col(MomCol::Path, L"Path", 360)});
    grid_->stretchColumn((int)MomCol::Path);
    grid_->initialSort((int)MomCol::LastSeen, true);
    grid_->keepLayout(setting::historyMothersColumns.name);
    grid_->setEmptyText(L"Nothing recorded starts other programs and leaves, or keeps launching short-lived ones",
                        L"No programs match the filter");
    grid_->table->typeAhead = false;
    grid_->table->multiSelect = false;
    grid_->onSelection = [this] {
        host_.changed();
    };
    grid_->onContext = [this](const GridRow* row, int, Point pos) {
        menu(row, pos);
    };
    grid_->onActivate = [this](const GridRow& row) {
        if (row.data >= groups_.size()) return;
        const MotherGroup& g = groups_[(size_t)row.data];
        host_.showInTimeline(TimelineFilter::forProgram(g.name, g.path));
    };
    grid_->onTooltip = [this](const GridRow& row, int column) {
        if (row.data >= groups_.size() || (MomCol)column != MomCol::StartedBy) return std::wstring();
        const MotherGroup& g = groups_[(size_t)row.data];
        return g.restartedBy.detail + (g.restartChain.empty() ? L"" : L"\n" + g.restartChain);
    };
    grid_->onChar = [this](wchar_t ch) {
        return typeToFilter(cx_, ch);
    };
}

const MotherGroup* HistoryMothers::selected() const {
    const GridRow* row = grid_->focused();
    return row && row->data < groups_.size() ? &groups_[(size_t)row->data] : nullptr;
}

std::wstring HistoryMothers::summary() const {
    return groups_.empty() ? std::wstring() : format(L"%d programs", grid_->shown());
}

void HistoryMothers::onSample() {
    if (cx_.history.revision() != shownRevision_) refresh();
}

void HistoryMothers::refresh() {
    std::shared_ptr<void> ticket = making_.request();
    if (!ticket) return;   // one is being made, and another follows: that one began before the latest change
    struct Built {
        u64 revision = 0;
        std::vector<MotherGroup> groups;
    };
    cx_.work.run(
        *lane_, alive_,
        [&history = cx_.history] {
            Built b;
            b.revision = history.revision();
            b.groups = history.mothers();
            return b;
        },
        [this, ticket](Built* b) {
            const bool again = making_.arrived();
            if (b) {
                shownRevision_ = b->revision;
                show(std::move(b->groups));
            }
            if (again) refresh();
        });
}

void HistoryMothers::show(std::vector<MotherGroup> groups) {
    std::vector<GridRow> rows;
    rows.reserve(groups.size());
    for (size_t i = 0; i < groups.size(); ++i)
        rows.push_back(rowOf(groups[i], i, cx_.files));
    groups_ = std::move(groups);
    grid_->setRows(std::move(rows));
    host_.changed();
    invalidate();
}

void HistoryMothers::menu(const GridRow* row, Point pos) {
    Window* w = window();
    if (!w) return;
    Menu m;
    if (row && row->data < groups_.size()) {
        // the program as it is now: the list is made anew while the menu is open
        const MotherGroup g = groups_[(size_t)row->data];
        m.add(L"Show its runs in the timeline", [this, filter = TimelineFilter::forProgram(g.name, g.path)] {
             host_.showInTimeline(filter);
         }).makeDefault();
        m.sep();
        m.add(L"Open file location", [this, path = g.path] { openLocation(cx_, path); }).enable(!g.path.empty());
        const std::wstring entry = originEntryText(g.restartedBy);
        const std::wstring disable =
            entry.empty() ? std::wstring(L"Disable what starts it") : L"Disable " + entry + L"\u2026";
        m.add(disable, [this, g] {
             disableOrigin(cx_, g.restartedBy, g.restartedById, g.name, alive_);
         }).enable(!entry.empty());
        m.add(g.runningTree.empty() ? std::wstring(L"End the tree")
                                    : format(L"End the tree  (%zu running)\u2026", g.runningTree.size()),
              [this, g] { endTree(cx_, g); })
            .enable(!g.runningTree.empty());
        m.sep();
        addWebSearch(cx_, m, L"Search online", g.name);
        m.add(L"Copy path", [this, path = g.path] { copyText(cx_, path, L"path"); }).enable(!g.path.empty());
        m.add(L"Copy row\tCtrl+C", [this] { grid_->table->copySelection(); });
        m.sep();
    }
    m.add(L"Refresh\tF5", [this] { refresh(); });
    popupWhileAlive(alive_, m, *w, pos);
}

}   // namespace app
