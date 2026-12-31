#include "views/processes_view.h"

#include "views/detail_pane.h"
#include "views/grid.h"
#include "views/history_pane.h"
#include "views/page_parts.h"
#include "views/proc_model.h"
#include "views/process_dialogs.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

// Rows of a very deep tree are all listed, but stop moving further right at this depth.
constexpr int kDeepestIndent = 40;

ListMode modeFrom(int number) {
    return number >= 0 && number < static_cast<int>(ListMode::Count) ? static_cast<ListMode>(number) : ListMode::Tree;
}

}   // namespace

// ================================================================ construction
ProcessesPage::ProcessesPage(const PageContext& context)
    : Page(context), files_(factsFrom(cx_.files)), list_(std::make_unique<ProcListModel>()) {
    const SettingsStore& st = cx_.settings;
    mode_ = modeFrom(st.get(setting::processesMode));
    detailsVisible_ = st.get(setting::processesDetails);
    subtreeTotals_ = st.get(setting::processesSubtreeTotals);
    buildToolbar();
    buildTable();
    buildDetails();
}

ProcessesPage::~ProcessesPage() {
    *alive_ = false;
}

// The page has been taken out of the window: what is still being done for it finds nobody, and nobody
// reads the threads any more that the sampler collects for its details pane.
void ProcessesPage::onRemoved() {
    *alive_ = false;
    cx_.samples.setDetailPid(0);
}

void ProcessesPage::buildToolbar() {
    modeSeg_ = add<Segmented>();
    modeSeg_->scriptId = L"processes.mode";
    modeSeg_->accessName = L"Show as";
    modeSeg_->options = {{L"Tree", icon::Tree, L"Parent/child process tree", L"mode.tree"},
                         {L"Apps", icon::Apps,
                          L"Grouped: apps, background processes and Windows processes, combined by name", L"mode.apps"},
                         {L"Users", icon::Users, L"Grouped by the account each process runs as", L"mode.users"},
                         {L"List", icon::List, L"Flat list of every process", L"mode.list"}};
    modeSeg_->select(static_cast<int>(mode_));
    modeSeg_->onChange = [this](int i) {
        setMode(modeFrom(i));
    };

    endBtn_ = add<Button>(L"End task", icon::Cancel, Button::Style::Standard);
    endBtn_->scriptId = L"processes.end";
    endBtn_->tip = L"End the selected processes  (Del)   \u2022   Shift+Del ends the whole process tree";
    endBtn_->onClick = [this] {
        endSelected(false);
    };
    detailsBtn_ = add<Button>(L"Details", icon::Info, Button::Style::Standard);
    detailsBtn_->scriptId = L"processes.details";
    detailsBtn_->tip = L"Show or hide the details pane for the selected process  (Enter shows it)";
    detailsBtn_->onClick = [this] {
        setDetailsVisible(!detailsVisible_);
    };
    detailsBtn_->setChecked(detailsVisible_);
    finderBtn_ = add<FinderButton>();
    finderBtn_->scriptId = L"processes.finder";
    finderBtn_->onPick = [this](u32 pid) {
        selectPid(pid);
        if (Window* w = window()) {
            SetForegroundWindow(w->hwnd());
            const auto& snap = list_->snapshot();
            const ProcRow* p = snap ? snap->find(pid) : nullptr;
            w->toast(p ? format(L"That window belongs to %s (PID %u)", p->id->name.c_str(), pid)
                       : format(L"That window belongs to PID %u", pid));
        }
    };
    moreBtn_ = add<Button>(L"", icon::More, Button::Style::Subtle);
    moreBtn_->scriptId = L"processes.options";
    moreBtn_->tip = L"View options";
    moreBtn_->onClick = [this] {
        showOptionsMenu();
    };
}

void ProcessesPage::buildTable() {
    table_ = add<Table>();
    table_->scriptId = L"processes.table";
    table_->accessName = L"Processes";
    table_->treeColumnId = columnId(ProcCol::Name);
    table_->flexColumnId = columnId(ProcCol::Name);
    table_->showHeaderValues = true;
    table_->freezeFirstColumn = true;
    table_->typeAhead = false;
    setUpColumns();
    if (const std::wstring saved = cx_.settings.get(setting::processesColumns); !saved.empty())
        table_->loadLayout(saved);
    // (What is listed and in what order does not depend on the layout: sorting has its own call, sortBy.)
    table_->onLayoutChanged = [this] {
        cx_.settings.set(setting::processesColumns, table_->saveLayout());
    };
    table_->onResetColumns = [this] {
        setUpColumns();
        cx_.settings.remove(setting::processesColumns.name);
        rebuild();
    };
    table_->setRowHeight(cx_.options.rowHeight());
    table_->setModel(this);
    updateEmptyText();
}

void ProcessesPage::buildDetails() {
    pane_ = std::make_unique<BottomPane>(*this, cx_.settings, setting::processesDetailHeight);
    detail_ = add<DetailPane>(cx_);
    detail_->onClose = [this] {
        setDetailsVisible(false);
    };
    detail_->onNavigateToProcess = [this](u32 pid) {
        selectPid(pid);
    };
}

// The columns as a fresh installation has them, in creation order.
void ProcessesPage::setUpColumns() {
    std::vector<TableColumn> columns;
    for (const ProcColumn& c : procColumns()) {
        TableColumn& out = columns.emplace_back();
        out.id = columnId(c.id);
        out.title = c.title;
        out.width = c.width;
        out.align = c.align;
        out.category = c.category;
        out.defaultDescending = c.descendingFirst;
        out.tip = c.tip;
        // With administrator rights, network traffic is known for each process through event tracing.
        const bool traffic = c.id == ProcCol::NetSend || c.id == ProcCol::NetRecv;
        out.visible = c.shown || (traffic && cx_.run.elevated);
        if (c.id == ProcCol::Name) {
            out.canHide = false;
            out.minWidth = 150;
        }
    }
    table_->setColumns(std::move(columns));
    branchColumn_ = -1;
    table_->sortColumn = -1;
    table_->sortDescending = false;
}

// ================================================================ page plumbing
void ProcessesPage::onSnapshot(const std::shared_ptr<const Snapshot>& snap) {
    // From here on everything on this page, the details pane included, goes by this sample.
    list_->setSnapshot(snap, cx_.options.highlightSecs);
    if (!visible) return;   // another page is showing: the rows are made when this one is shown again
    rebuild();
    detail_->onSnapshot(list_->snapshot());
}

void ProcessesPage::onShown() {
    list_->setSnapshot(cx_.samples.latest(), cx_.options.highlightSecs);
    rebuild();
    if (list_->snapshot()) detail_->onSnapshot(list_->snapshot());
}

void ProcessesPage::onFilter(const std::wstring& text) {
    if (text == filterText_) return;
    filterText_ = text;
    list_->setFilter(ProcFilter(text));
    rebuild();
}

void ProcessesPage::onOptionsChanged() {
    table_->setRowHeight(cx_.options.rowHeight());
    if (cx_.options.highlightSecs <= 0) list_->forgetExited();
    rebuild();
}

void ProcessesPage::saveState() {
    SettingsStore& st = cx_.settings;
    st.set(setting::processesMode, static_cast<int>(mode_));
    st.set(setting::processesDetails, detailsVisible_);
    st.set(setting::processesSubtreeTotals, subtreeTotals_);
    st.set(setting::processesColumns, table_->saveLayout());
}

std::wstring ProcessesPage::filterProblem() const {
    return list_->filter().problem();
}

Widget* ProcessesPage::defaultFocus() {
    return table_;
}

void ProcessesPage::showMode(std::wstring_view name) {
    static constexpr std::pair<const wchar_t*, Mode> kNames[] = {{L"tree", Mode::Tree},
                                                                 {L"apps", Mode::Groups},
                                                                 {L"groups", Mode::Groups},
                                                                 {L"users", Mode::Users},
                                                                 {L"list", Mode::List}};
    for (const auto& [known, mode] : kNames)
        if (equalsI(name, known)) setMode(mode);
}

void ProcessesPage::setMode(Mode m) {
    if (m == mode_) return;
    mode_ = m;
    modeSeg_->select(static_cast<int>(m));
    cx_.settings.set(setting::processesMode, static_cast<int>(m));
    rebuild();
    const int focused = table_->focusRow();
    if (focused >= 0) table_->scrollToRow(focused, true);
}

void ProcessesPage::setDetailsVisible(bool on) {
    detailsVisible_ = on;
    detailsBtn_->setChecked(on);
    cx_.settings.set(setting::processesDetails, on);
    // Nothing that is not on the screen may go on receiving keys.
    if (Window* w = window(); w && !on && w->focus() && w->focus()->isInside(detail_)) w->setFocus(table_);
    selectionChanged();
    layout();
    invalidate();
}

void ProcessesPage::openDetails(std::wstring_view tab) {
    setDetailsVisible(true);
    if (!tab.empty()) detail_->selectTab(tab);
}

void ProcessesPage::layout() {
    Rect r = bounds;
    r.takeTop(kToolbarHeight);
    toolbarEnd_ = layoutToolbar({modeSeg_, endBtn_, detailsBtn_, finderBtn_, moreBtn_});
    detail_->setVisible(detailsVisible_);
    if (detailsVisible_)
        detail_->setBounds(pane_->place(r));
    else
        pane_->hide();
    table_->setBounds(r);
}

void ProcessesPage::paint(Canvas& c) {
    const Theme& t = c.theme();
    paintToolbarBackground(c);
    paintToolbarSummary(c, *this, toolbarEnd_,
                        list_->filter().empty() ? format(L"%d processes", list_->listed())
                                                : format(L"%d of %d", list_->matching(), list_->listed()));
    paintChildren(c);
    c.hline(bounds.x, bounds.r(), bounds.y + kToolbarHeight - c.onePx(), t.hairline);
}

// ================================================================ the list
void ProcessesPage::rebuild() {
    ProcListModel::Layout how;
    how.mode = mode_;
    how.subtreeTotals = subtreeTotals_;
    how.pseudoProcesses = cx_.options.showPseudoProcesses;
    how.highlightSecs = cx_.options.highlightSecs;
    how.sortColumn = table_->sortColumn;
    how.descending = table_->sortDescending;
    list_->rebuild(how, *files_);

    const auto& snap = list_->snapshot();
    if (detailPid_ && snap) {
        // Once the process in the details pane has gone, its id may be given to another one: the
        // sampler must not go on reading threads under that number.
        const ProcRow* p = snap->find(detailPid_);
        if (!p || p->key() != detailKey_) {
            detailPid_ = 0;
            cx_.samples.setDetailPid(0);
        }
    }
    updateHeaderValues();
    updateSortTip();
    updateEmptyText();
    table_->dataChanged();
    if (pendingSelectPid_ && snap) selectPid(std::exchange(pendingSelectPid_, 0u));
    updateToolbar();
}

void ProcessesPage::updateHeaderValues() {
    const auto& snap = list_->snapshot();
    if (!snap) return;
    const SystemStats& s = snap->sys;
    double io = 0, sent = 0, received = 0;
    for (const ProcRow& p : snap->procs) {
        io += p.ioRate();
        sent += p.netSendRate;
        received += p.netRecvRate;
    }
    float gpu = 0;
    for (const auto& g : s.gpus)
        gpu = std::max(gpu, g.usage);
    const auto head = [this](ProcCol id, std::wstring value) {
        if (TableColumn* c = table_->column(columnId(id))) c->headerValue = std::move(value);
    };
    head(ProcCol::Cpu, fmtPercent(s.cpu.usage, 0));
    head(ProcCol::Mem, fmtPercent(s.mem.usedPct, 0));
    head(ProcCol::IoTotal, fmtRate(io));
    head(ProcCol::Gpu, fmtPercent(gpu, 0));
    head(ProcCol::Threads, fmtCount(snap->totals.threads));
    head(ProcCol::Handles, fmtCompact((double)snap->totals.handles));
    head(ProcCol::NetSend, fmtRate(sent));
    head(ProcCol::NetRecv, fmtRate(received));
    head(ProcCol::Commit, s.mem.commitLimit
                              ? fmtPercent(100.0 * (double)s.mem.commitUsed / (double)s.mem.commitLimit, 0)
                              : std::wstring());
}

// The heading of the column a tree is sorted by says that its branches go by their totals.
void ProcessesPage::updateSortTip() {
    const ProcColumn* sorted = mode_ == Mode::Tree && subtreeTotals_ ? procColumn(table_->sortColumn) : nullptr;
    const int now = sorted && sorted->sum ? table_->sortColumn : -1;
    if (now == branchColumn_) return;
    for (const int id : {branchColumn_, now}) {
        const ProcColumn* c = procColumn(id);
        TableColumn* head = c ? table_->column(id) : nullptr;
        if (!head) continue;
        head->tip = c->tip;
        if (id == now)
            head->tip += std::wstring(head->tip.empty() ? L"" : L"\n") +
                         L"Sorted by the total of each branch: a process and everything it started";
    }
    branchColumn_ = now;
}

// Why there is nothing in the list, for when there is nothing in it.
void ProcessesPage::updateEmptyText() {
    const ProcFilter& filter = list_->filter();
    table_->emptyText = !filter.problem().empty() ? filter.problem()
                        : !filter.empty()         ? L"No processes match the filter"
                        : list_->snapshot()       ? L"No processes"
                                                  : L"Reading the list of processes\u2026";
}

void ProcessesPage::updateToolbar() {
    // Is anything selected that can be ended and is not being ended already?
    const auto selected = selectedProcesses();
    endBtn_->setEnabled(
        std::any_of(selected.begin(), selected.end(), [&](const ProcRow* p) { return !ending_.count(p->key()); }));
}

// ================================================================ table model
int ProcessesPage::rowCount() const {
    return (int)list_->rows().size();
}

u64 ProcessesPage::rowKey(int row) const {
    const ProcListModel::Row* r = list_->rowAt(row);
    return r ? r->key : 0;
}

int ProcessesPage::rowOfKey(u64 key) const {
    return list_->rowOfKey(key);
}

void ProcessesPage::sortBy(int, bool) {
    rebuild();
}

void ProcessesPage::rowInfo(int row, TableRowInfo& info) const {
    const ProcListModel::Row* r = list_->rowAt(row);
    if (!r) return;
    info.depth = std::min(r->depth, kDeepestIndent);   // (every row is listed, however deep; the indent stops growing)
    info.hasChildren = r->hasChildren;
    info.expanded = r->expanded;
    info.isGroup = r->kind == ProcListModel::RowKind::Section;
    const ProcListModel::Item* it = list_->process(*r);
    if (!it) return;
    info.dim = r->context || it->gone() || (it->row->flags & PF_Suspended);
    if (it->state != ItemState::Running) {
        info.hasTint = true;
        info.tint = changeTint(theme(), it->gone() ? RowChange::Removed : RowChange::Added);
    }
}

void ProcessesPage::toggleExpand(int row) {
    const ProcListModel::Row* r = list_->rowAt(row);
    if (!r || !r->hasChildren) return;
    const u64 key = r->key;
    list_->toggle(*r);
    rebuild();
    // Its place among its neighbours may have changed: keep it in sight. (Not that of a branch sorted
    // by its total, which is the same open and closed.)
    const int now = rowOfKey(key);
    if (now >= 0) table_->scrollToRow(now);
}

void ProcessesPage::openAll(bool open) {
    list_->setAllOpen(open);
    rebuild();
}

void ProcessesPage::activate(int row) {
    const ProcListModel::Row* r = list_->rowAt(row);
    if (!r) return;
    if (!list_->process(*r))
        toggleExpand(row);
    else if (!detailsVisible_)
        setDetailsVisible(true);
    else if (Window* w = window())
        w->setFocus(table_);
}

// ================================================================ selection
std::vector<const ProcRow*> ProcessesPage::selectedProcesses() const {
    std::vector<const ProcRow*> out;
    std::unordered_set<u64> seen;
    auto take = [&](const ProcListModel::Item& it) {
        if (it.actionable() && seen.insert(it.row->key()).second) out.push_back(it.row);
    };
    // While a filter is on, the tree keeps the ancestors of each match as dimmed rows, for
    // orientation. "Select all" and a range select take those along; an action on the selection
    // must not: the filter said they were not wanted. One such row selected by itself was chosen.
    const std::vector<int> selected = table_->selectedRows();
    for (int row : selected) {
        const ProcListModel::Row* r = list_->rowAt(row);
        if (!r) continue;
        if (const ProcListModel::Item* it = list_->process(*r)) {
            if (!r->context || selected.size() == 1) take(*it);
        } else if (r->kind == ProcListModel::RowKind::NameGroup) {
            for (int m : list_->group(*r).members)
                take(list_->item(m));
        }
    }
    return out;
}

const ProcRow* ProcessesPage::focusedProcess() const {
    const ProcListModel::Row* r = list_->rowAt(table_->focusRow());
    const ProcListModel::Item* it = r && table_->isSelected(r->key) ? list_->process(*r) : nullptr;
    return it && it->actionable() ? it->row : nullptr;
}

void ProcessesPage::selectionChanged() {
    const ProcRow* p = detailsVisible_ ? focusedProcess() : nullptr;
    detailPid_ = p ? p->pid() : 0;
    detailKey_ = p ? p->key() : 0;
    detail_->show(list_->snapshot(), p);
    cx_.samples.setDetailPid(detailPid_);
    updateToolbar();
}

void ProcessesPage::selectPid(u32 pid) {
    const auto snap = list_->snapshot();
    if (!snap) {
        pendingSelectPid_ = pid;
        return;
    }
    Window* w = window();
    const ProcRow* p = snap->find(pid);
    if (!p || ((p->flags & PF_Pseudo) && !cx_.options.showPseudoProcesses)) {
        if (w) w->toast(format(L"PID %u is not in the list", pid), true);
        return;
    }
    const u64 key = p->key();
    if (rowOfKey(key) < 0) {
        // It is hidden: by the filter, or in a branch or group that is closed. Only what is in the
        // way is changed.
        ListedProcess listed;
        listed.row = p;
        if (!list_->filter().empty() && !list_->filter().matches(listed, snap->time, *files_)) {
            filterText_.clear();
            list_->setFilter(ProcFilter());
            cx_.host.setSearchText(L"");
            rebuild();
        }
        if (rowOfKey(key) < 0) {
            list_->reveal(*p);
            rebuild();
        }
    }
    const int row = rowOfKey(key);
    if (row < 0) {
        if (w) w->toast(format(L"PID %u is not in the list", pid), true);
        return;
    }
    table_->selectRow(row, false);
    table_->scrollToRow(row, true);
    if (w) w->setFocus(table_);
}

std::unique_ptr<Page> makeProcessesPage(const PageContext& cx, ProcessNavigator*& processes) {
    auto page = std::make_unique<ProcessesPage>(cx);
    processes = page.get();
    return page;
}

}   // namespace app
