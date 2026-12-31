#include "views/detail_pane.h"

#include "ui/graph.h"
#include "views/detail_tabs.h"
#include "views/page_parts.h"
#include "views/proc_actions.h"
#include "views/proc_info.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

// ---------------------------------------------------------------- measures (DIPs)
constexpr float kHeadHeight = 38.f, kTabRowHeight = 32.f;
constexpr float kChromeHeight = kHeadHeight + kTabRowHeight;   // everything above the content
constexpr float kButton = 28.f, kButtonTop = 5.f;
constexpr float kCloseRight = 38.f, kRefreshRight = 70.f;   // left edges, from the right of the pane
constexpr float kButtonsWidth = 84.f;                       // what the heading leaves free for them
constexpr float kGraphGap = 12.f, kGraphCaption = 20.f;

// how long a selected process must stay selected before anything is read about it
constexpr u32 kSelectionDelayMs = 150;

struct GraphInfo {
    const wchar_t* name;
    Ring ProcSeries::* samples;
    Series color;
    float leastTop;   // the scale never ends below this
    float base;       // 1024 for bytes
    std::wstring (*text)(float v);
};
constexpr int kGraphs = 4;
constexpr GraphInfo kGraphInfo[kGraphs] = {
    {L"CPU", &ProcSeries::cpu, Series::Blue, 4.f, 1000.f,
     [](float v) {
         return fmtPercent(v, 1);
     }},
    // (kept in MB)
    {L"Memory", &ProcSeries::mem, Series::Violet, 8.f, 1024.f,
     [](float v) {
         return fmtBytes((u64)(std::max(0.0, (double)v) * 1048576.0));
     }},
    {L"I/O", &ProcSeries::io, Series::Aqua, 4096.f, 1024.f,
     [](float v) {
         return fmtRate(v);
     }},
    {L"GPU", &ProcSeries::gpu, Series::Magenta, 4.f, 1000.f,
     [](float v) {
         return fmtPercent(v, 1);
     }},
};
constexpr size_t kGraphSpan = 120;   // samples

// ---------------------------------------------------------------- names
// What other programs call a tab, and the list it shows: "details.handles" (see ui::Widget::scriptId).
std::wstring idOf(DetailTab tab) {
    return L"details." + toLower(detailTabInfo(tab).name);
}

// ---------------------------------------------------------------- settings
std::wstring columnsKey(DetailTab tab) {
    return L"detail.cols." + toLower(detailTabInfo(tab).name);
}

// Settings written before tabs were remembered by name have the tab's number instead. (The numbers
// are the ones DetailTab still has.)
DetailTab savedTab(const SettingsStore& settings) {
    const std::wstring saved = settings.get(setting::detailTab);
    for (int i = 0; i < kDetailTabs; ++i) {
        const DetailTab tab = static_cast<DetailTab>(i);
        if (equalsI(saved, detailTabInfo(tab).name) || saved == format(L"%d", i)) return tab;
    }
    return DetailTab::Overview;
}
void adoptNumberedColumns(SettingsStore& settings, DetailTab tab) {
    const std::wstring numbered = format(L"detail.cols.%d", static_cast<int>(tab)), layout = settings.str(numbered);
    if (layout.empty()) return;
    if (settings.str(columnsKey(tab)).empty()) settings.set(columnsKey(tab), layout);
    settings.remove(numbered);
}

}   // namespace

struct DetailPane::Impl {
    explicit Impl(const PageContext& context) : cx(context) {}

    const PageContext& cx;
    DetailPane* self = nullptr;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);   // for what is answered after the pane may have gone

    // What is shown: the process (it and no other: `target` carries its creation time), and the
    // sample it is looked up in.
    std::shared_ptr<const Snapshot> snap;
    ProcRef target;
    u64 key = 0;
    ActionTarget owner;   // the same, for questions that name it
    bool live = false;    // it is in that sample; otherwise it has exited, or there is none

    DetailTab tab = DetailTab::Overview;
    TabBar* tabs = nullptr;
    Button* closeBtn = nullptr;
    Button* refreshBtn = nullptr;
    Graph* graphs[kGraphs] = {};
    Grid* grids[kDetailTabs] = {};
    Rect content;
    Rect graphRects[kGraphs];

    // What has been read for the tabs that do not come out of the sample.
    struct Page {
        bool loaded = false, loading = false;
        std::wstring error, incomplete;
        LatestTask reading;   // one at a time for each tab, and only for the process shown now
    } pages[kDetailTabs];
    std::vector<ModuleInfo> modules;   // for the Modules tab, and to name the places threads started at
    LatestTask readingModules;         // ... when only the Threads tab needs them
    bool modulesRequested = false;
    std::vector<HandleInfo> handles;   // as they were when they were listed
    std::vector<HWND> windows;
    std::unordered_map<u32, u64> threadCreated;   // thread id -> creation time, as listed
    // What the overview graphs are drawn from. Held here for when the process has gone and the
    // program lets go of it.
    std::shared_ptr<const ProcSeries> series;

    Page& page(DetailTab t) { return pages[static_cast<int>(t)]; }
    Grid* grid(DetailTab t) { return grids[static_cast<int>(t)]; }

    const ProcRow* row() const {
        const ProcRow* p = snap && key ? snap->find(target.pid) : nullptr;
        return p && p->key() == key ? p : nullptr;
    }

    // ---------------------------------------------------------------- which process
    // Forgets everything about the process that was shown, and stops what is being read about it.
    void clear() {
        for (Graph* g : graphs)
            g->series.clear();
        series.reset();
        for (int i = 0; i < kDetailTabs; ++i) {
            pages[i].reading.cancel();
            pages[i].loaded = pages[i].loading = false;
            pages[i].error.clear();
            pages[i].incomplete.clear();
            grids[i]->setRows({});
        }
        readingModules.cancel();
        modulesRequested = false;
        modules.clear();
        handles.clear();
        windows.clear();
        threadCreated.clear();
    }

    // The controls are there only while there is a process they are about: what cannot be seen must
    // not take clicks or keys either.
    void showControls() {
        Window* w = self->window();
        const bool keysHere = w && w->focus() && w->focus()->isInside(self);
        tabs->setVisible(live);
        refreshBtn->setVisible(live);
        for (int i = 0; i < kDetailTabs; ++i)
            grids[i]->setVisible(live && i == static_cast<int>(tab));
        for (Graph* g : graphs)
            g->setVisible(live && tab == DetailTab::Overview);
        // What is hidden gives up the keyboard. It stays in this pane, and does not go to the process
        // list: a key meant for what was shown here must not act there.
        if (keysHere && (!w->focus() || !w->focus()->isInside(self))) w->setFocus(self);
    }

    void setTab(DetailTab t) {
        tab = t;
        tabs->select(static_cast<int>(t));
        cx.settings.set(setting::detailTab, detailTabInfo(t).name);
        showControls();
        update(0);
        self->layout();
        self->invalidate();
    }

    // ---------------------------------------------------------------- filling the tabs
    // Brings the tab that is showing up to date. `delayMs`: how long to wait before reading
    // anything that takes a worker.
    void update(u32 delayMs) {
        const ProcRow* p = row();
        if (!p) return;
        if (tab == DetailTab::Overview)
            updateOverview(*p);
        else if (tab == DetailTab::Threads)
            updateThreads(*p, delayMs);
        else if (!page(tab).loading && (detailTabInfo(tab).live || !page(tab).loaded))
            read(tab, delayMs);
    }

    void reload() {
        if (!live) return;
        page(tab).loaded = page(tab).loading = false;   // (a reading that is under way starts again)
        update(0);
        self->invalidate();
    }

    void updateOverview(const ProcRow& p) {
        if (auto latest = cx.series.proc(target)) series = std::move(latest);   // (kept when there is none any more)
        const Theme& t = self->window() ? self->window()->theme() : Theme::darkTheme();
        for (int i = 0; i < kGraphs; ++i) {
            graphs[i]->series.clear();
            if (series) {
                // (shares the whole of it)
                std::shared_ptr<const Ring> samples(series, &((*series).*kGraphInfo[i].samples));
                graphs[i]->series.push_back(
                    GraphSeries{std::move(samples), t.series[kGraphInfo[i].color], L"", true, 1.f});
            }
            graphs[i]->intervalSec = (float)cx.series.secondsPerSlot();
        }
        grid(DetailTab::Overview)->setRows(overviewRows(p, *snap, cx.files.facts(p.id->path, p.id->packageFullName)));
    }

    void updateThreads(const ProcRow& p, u32 delayMs) {
        if (!modulesRequested && modules.empty()) {
            readingModules.start(
                cx.work, delayMs,
                [ref = target](const LatestTask::Stop&) {
                    std::vector<ModuleInfo> out;
                    enumModules(ref, out);   // (without them the addresses are shown as numbers)
                    return out;
                },
                [this](std::vector<ModuleInfo>* read) {
                    if (!read || !modules.empty()) return;
                    modules = std::move(*read);
                    if (const ProcRow* now = tab == DetailTab::Threads ? row() : nullptr) updateThreads(*now, 0);
                    self->invalidate();
                });
            modulesRequested = true;
        }
        Grid* g = grid(DetailTab::Threads);
        g->setEmptyText(p.threadRows ? L"No threads" : L"Collecting thread data\u2026");
        threadCreated.clear();
        if (!p.threadRows) {
            g->setRows({});
            return;
        }
        for (const ThreadRow& t : *p.threadRows)
            threadCreated[t.tid] = t.createTime;
        g->setRows(threadRows(*p.threadRows, modules));
    }

    void read(DetailTab t, u32 delayMs) {
        page(t).reading.start(
            cx.work, delayMs, [t, ref = target](const LatestTask::Stop& stop) { return readTab(t, ref, stop); },
            [this, t](TabContent* c) {
                Page& p = page(t);
                p.loading = false;
                p.loaded = true;
                if (c) {
                    p.error = std::move(c->error);
                    if (c->denied && !cx.run.elevated)
                        p.error += L"  Restart as administrator to inspect this process.";
                    p.incomplete = std::move(c->incomplete);
                    if (t == DetailTab::Modules)
                        modules = std::move(c->modules);
                    else if (t == DetailTab::Handles)
                        handles = std::move(c->handles);
                    else if (t == DetailTab::Windows)
                        windows = std::move(c->windows);
                    grid(t)->setRows(std::move(c->rows));
                } else {
                    p.error = kNoMeans;
                }
                self->invalidate();
            });
        page(t).loading = true;
    }

    // ---------------------------------------------------------------- menus
    void copyRow(Menu& m, DetailTab t) {
        m.add(L"Copy row\tCtrl+C", [this, t] { grid(t)->table->copySelection(); });
    }

    void plainMenu(DetailTab t, const GridRow& r, int col, Point pos) {
        Menu m;
        if (col >= 0 && (size_t)col < r.cells.size() && !r.cells[(size_t)col].empty())
            m.add(L"Copy value", [this, text = r.cells[(size_t)col]] { copyText(cx, text, L"value"); });
        copyRow(m, t);
        popupWhileAlive(alive, m, *self->window(), pos);
    }

    void threadMenu(const GridRow& r, Point pos);
    void analyzeWait(const ThreadRef& thread);
    void moduleMenu(const GridRow& r, Point pos);
    void handleMenu(const GridRow& r, Point pos);
    void windowMenu(const GridRow& r, Point pos);

    void buildControls();
    void buildGraphs();
    void buildLists();
};

// ================================================================ menus
namespace {

// Does something to a thread on a worker and reports.
void actOnThread(const PageContext& cx, const ThreadRef& thread, std::wstring (*act)(const ThreadRef&),
                 const wchar_t* done) {
    cx.work.run([thread, act] { return act(thread); },
                [&cx, done](std::wstring* error) {
                    cx.samples.refreshNow();
                    if (error && error->empty())
                        cx.host.say(done);
                    else
                        cx.host.say(L"Failed: " + (error ? *error : std::wstring(kNoMeans)), true);
                });
}

std::wstring describeChain(const std::vector<WaitNode>& chain, bool deadlock) {
    std::wstring text = deadlock ? L"DEADLOCK DETECTED\n\n" : L"";
    int step = 0;
    for (const WaitNode& n : chain) {
        text += format(L"%d.  %s", ++step, n.objectType.c_str());
        if (n.pid) text += format(L"  PID %u", n.pid);
        if (n.tid) text += format(L"  TID %u", n.tid);
        if (!n.processName.empty()) text += L"  " + n.processName;
        if (!n.objectName.empty()) text += L"  " + n.objectName;
        if (!n.status.empty()) text += L"  \u2014 " + n.status;
        text += L"\n";
    }
    if (chain.size() <= 1) text += L"\nThe thread is not blocked on another thread.";
    return text;
}

}   // namespace

void DetailPane::Impl::threadMenu(const GridRow& r, Point pos) {
    // The thread as it was listed: its id, its process and when it was created. A thread id is
    // handed out again like a process id; the action is for this thread or for none.
    ThreadRef thread;
    thread.tid = (u32)r.data;
    thread.pid = target.pid;
    if (const auto it = threadCreated.find(thread.tid); it != threadCreated.end()) thread.created = it->second;
    const std::wstring of = format(L"thread %u of %s (PID %u)", thread.tid, owner.name.c_str(), thread.pid);
    const std::wstring warning =
        owner.critical ? L" Windows cannot run without this process: this can stop or crash the whole system." : L"";
    Window* w = self->window();
    const PageContext& around = cx;   // (the questions are still open when this pane may have gone)
    Menu m;
    m.add(L"Suspend thread", [w, &around, thread, of, warning, critical = owner.critical] {
        auto suspend = [&around, thread] {
            actOnThread(around, thread, [](const ThreadRef& t) { return suspendThread(t); }, L"Thread suspended");
        };
        if (critical)
            showConfirm(*w, L"Suspend a thread of a system process?", L"This suspends " + of + L"." + warning,
                        L"Suspend it anyway", ui::Care::Grave, suspend);
        else
            suspend();
    });
    m.add(L"Resume thread", [&around, thread] {
        actOnThread(around, thread, [](const ThreadRef& t) { return resumeThread(t); }, L"Thread resumed");
    });
    m.add(L"Terminate thread\u2026", [w, &around, thread, of, warning, critical = owner.critical] {
        showConfirm(
            *w, L"Terminate thread?",
            L"Terminating " + of + L" can leave the process in an inconsistent state and corrupt its data." + warning,
            L"Terminate", critical ? ui::Care::Grave : ui::Care::Danger, [&around, thread] {
                actOnThread(
                    around, thread, [](const ThreadRef& t) { return terminateThread(t); }, L"Thread terminated");
            });
    });
    m.sep();
    m.add(L"Analyze wait chain", [this, thread] { analyzeWait(thread); });
    copyRow(m, DetailTab::Threads);
    popupWhileAlive(alive, m, *w, pos);
}

void DetailPane::Impl::analyzeWait(const ThreadRef& thread) {
    struct Chain {
        std::wstring text, error;
    };
    cx.work.run(
        [thread] {
            Chain c;
            std::vector<WaitNode> nodes;
            bool deadlock = false;
            const InspectResult how = analyzeWaitChain(thread, nodes, deadlock);
            if (how.ok())
                c.text = describeChain(nodes, deadlock) + (how.incomplete.empty() ? L"" : L"\n" + how.incomplete);
            else
                c.error = how.message;
            return c;
        },
        [&host = cx.host, tid = thread.tid](Chain* c) {
            if (c && c->error.empty())
                showMessage(host.window(), format(L"Wait chain of thread %u", tid), c->text);
            else
                host.say(L"Wait chain unavailable: " + (c ? c->error : std::wstring(kNoMeans)), true);
        });
}

void DetailPane::Impl::moduleMenu(const GridRow& r, Point pos) {
    if (r.data >= modules.size()) return;
    const std::wstring path = modules[(size_t)r.data].path, name = modules[(size_t)r.data].name;
    HWND parent = self->window()->hwnd();
    Menu m;
    m.add(L"Open file location", [this, path] {
         cx.host.shellAction([path] { return openFileLocation(path); });
     }).enable(!path.empty());
    m.add(L"File properties", [this, path, parent] {
         cx.host.shellAction([path, parent] { return openFileProperties(path, parent); });
     }).enable(!path.empty());
    addWebSearch(cx, m, L"Search online", name);
    m.sep();
    m.add(L"Copy path", [this, path] { copyText(cx, path, L"path"); }).enable(!path.empty());
    copyRow(m, DetailTab::Modules);
    popupWhileAlive(alive, m, *self->window(), pos);
}

void DetailPane::Impl::handleMenu(const GridRow& r, Point pos) {
    if (r.data >= handles.size()) return;
    // The handle as it was listed. Handle values are used again as handles are closed and opened:
    // what is closed must be the object that was shown, not whatever has that value by now.
    const HandleInfo handle = handles[(size_t)r.data];
    Menu m;
    m.add(L"Close handle\u2026", [this, owner = owner, handle] {
        requestCloseHandle(cx, owner, handle, handle.name, [this, token = std::weak_ptr<bool>(alive), was = owner.key] {
            const auto live = token.lock();
            if (!live || !*live || was != key) return;
            page(DetailTab::Handles).loaded = false;   // the list is out of date, now or when it is looked at next
            if (tab == DetailTab::Handles) reload();
        });
    });
    m.add(L"Copy name", [this, name = handle.name] { copyText(cx, name, L"name"); }).enable(!handle.name.empty());
    copyRow(m, DetailTab::Handles);
    popupWhileAlive(alive, m, *self->window(), pos);
}

void DetailPane::Impl::windowMenu(const GridRow& r, Point pos) {
    if (r.data >= windows.size()) return;
    HWND window = windows[(size_t)r.data];
    Menu m;
    m.add(L"Bring to front",
          [this, window, ref = target] { requestWindowAction(cx, window, ref, WindowAction::ToFront); });
    m.add(L"Minimize", [this, window, ref = target] { requestWindowAction(cx, window, ref, WindowAction::Minimize); });
    m.add(L"Close window", [this, window, ref = target] { requestWindowAction(cx, window, ref, WindowAction::Close); });
    m.sep();
    copyRow(m, DetailTab::Windows);
    popupWhileAlive(alive, m, *self->window(), pos);
}

// ================================================================ construction
void DetailPane::Impl::buildControls() {
    tabs = self->add<TabBar>();
    tabs->scriptId = L"details.tabs";
    tabs->accessName = L"Details";
    for (int i = 0; i < kDetailTabs; ++i) {
        const DetailTab t = static_cast<DetailTab>(i);
        tabs->tabs.push_back(detailTabInfo(t).name);
        tabs->ids.push_back(idOf(t));
    }
    tabs->onChange = [this](int i) {
        setTab(static_cast<DetailTab>(std::clamp(i, 0, kDetailTabs - 1)));
    };
    closeBtn = self->add<Button>(L"", icon::Cancel, Button::Style::Subtle);
    closeBtn->scriptId = L"details.close";
    closeBtn->tip = L"Close the details pane  (Esc)";
    closeBtn->onClick = [this] {
        if (self->onClose) self->onClose();
    };
    refreshBtn = self->add<Button>(L"", icon::Refresh, Button::Style::Subtle);
    refreshBtn->scriptId = L"details.refresh";
    refreshBtn->tip = L"Reload this tab  (F5)";
    refreshBtn->onClick = [this] {
        reload();
    };
}

void DetailPane::Impl::buildGraphs() {
    for (int i = 0; i < kGraphs; ++i) {
        const GraphInfo& info = kGraphInfo[i];
        Graph* g = self->add<Graph>();
        g->accessName = info.name;   // (which the pane draws above it)
        g->span = kGraphSpan;
        g->fixedMax = 0;
        g->showLabels = false;
        g->minAutoMax = info.leastTop;
        g->niceBase = info.base;
        g->formatValue = info.text;
        graphs[i] = g;
    }
}

void DetailPane::Impl::buildLists() {
    for (int i = 0; i < kDetailTabs; ++i) {
        const DetailTab t = static_cast<DetailTab>(i);
        Grid* g = grids[i] = self->add<Grid>(gridHost(cx));
        g->table->typeAhead = true;
        g->nameList(idOf(t), detailTabInfo(t).name);
        setUpColumns(t, *g);
        adoptNumberedColumns(cx.settings, t);
        g->keepLayout(columnsKey(t));
        g->onContext = [this, t](const GridRow* r, int col, Point pos) {
            if (!r || !self->window()) return;
            switch (t) {
                case DetailTab::Threads: threadMenu(*r, pos); break;
                case DetailTab::Modules: moduleMenu(*r, pos); break;
                case DetailTab::Handles: handleMenu(*r, pos); break;
                case DetailTab::Windows: windowMenu(*r, pos); break;
                default: plainMenu(t, *r, col, pos); break;
            }
        };
    }
    grid(DetailTab::Network)->setEmptyText(L"This process has no open sockets");
    grid(DetailTab::Windows)->setEmptyText(L"This process owns no top-level windows");
    // Double-clicking the parent goes to that process.
    grid(DetailTab::Overview)->onActivate = [this](const GridRow& r) {
        if (r.data && self->onNavigateToProcess) self->onNavigateToProcess((u32)r.data);
    };
}

DetailPane::DetailPane(const PageContext& cx) : impl_(std::make_unique<Impl>(cx)) {
    Impl& d = *impl_;
    d.self = this;
    d.buildControls();
    d.buildGraphs();
    d.buildLists();
    d.tab = savedTab(cx.settings);
    d.tabs->select(static_cast<int>(d.tab));
    d.showControls();
}

DetailPane::~DetailPane() = default;

void DetailPane::onRemoved() {
    Impl& d = *impl_;
    *d.alive = false;
    for (Impl::Page& p : d.pages)
        p.reading.cancel();
    d.readingModules.cancel();
}

// ================================================================ the pane
void DetailPane::show(const std::shared_ptr<const Snapshot>& snap, const ProcRow* p) {
    Impl& d = *impl_;
    if ((p ? p->key() : 0) == d.key && !!p == !!d.target.pid) return;   // the same as before
    d.clear();
    d.snap = p ? snap : nullptr;
    d.target = p ? p->ref() : ProcRef();
    d.key = p ? p->key() : 0;
    d.owner = p ? targetOf(*p) : ActionTarget();
    d.live = p != nullptr;
    d.showControls();
    d.update(kSelectionDelayMs);
    invalidate();
}

void DetailPane::onSnapshot(const std::shared_ptr<const Snapshot>& snap) {
    Impl& d = *impl_;
    if (!d.key) return;
    d.snap = snap;
    if (!d.live) return;
    if (!d.row()) {   // it has just exited
        d.live = false;
        d.clear();
        d.showControls();
        invalidate();
        return;
    }
    if (visible && detailTabInfo(d.tab).live) d.update(0);
}

void DetailPane::selectTab(std::wstring_view name) {
    for (int i = 0; i < kDetailTabs; ++i)
        if (equalsI(detailTabInfo(static_cast<DetailTab>(i)).name, name)) impl_->setTab(static_cast<DetailTab>(i));
}

void DetailPane::layout() {
    Impl& d = *impl_;
    Rect r = bounds;
    const Rect head = r.takeTop(kHeadHeight);
    d.closeBtn->setBounds(Rect{head.r() - kCloseRight, head.y + kButtonTop, kButton, kButton});
    d.refreshBtn->setBounds(Rect{head.r() - kRefreshRight, head.y + kButtonTop, kButton, kButton});
    const Rect tabRow = r.takeTop(kTabRowHeight);
    d.tabs->setBounds(Rect{tabRow.x + 8, tabRow.y, tabRow.w - 16, tabRow.h});
    d.content = r;
    if (d.tab != DetailTab::Overview) {
        d.grid(d.tab)->setBounds(r);
        return;
    }
    // Two by two graphs, each under its caption, with the list beside them.
    const float graphsWidth = std::clamp(r.w * 0.44f, 260.f, 640.f);
    const Rect area = Rect{r.x, r.y, graphsWidth, r.h}.inset(12, 8, 12, 10);
    const float w = (area.w - kGraphGap) / 2, h = (area.h - kGraphGap) / 2;
    for (int i = 0; i < kGraphs; ++i) {
        d.graphRects[i] =
            Rect{area.x + (float)(i % 2) * (w + kGraphGap), area.y + (float)(i / 2) * (h + kGraphGap), w, h};
        d.graphs[i]->setBounds(d.graphRects[i].inset(0, kGraphCaption, 0, 0));
    }
    d.grid(DetailTab::Overview)->setBounds(Rect{r.x + graphsWidth, r.y, r.w - graphsWidth, r.h});
}

void DetailPane::paint(Canvas& c) {
    Impl& d = *impl_;
    const Theme& t = c.theme();
    c.fill(bounds, t.surface);
    const Rect head{bounds.x, bounds.y, bounds.w, kHeadHeight};
    const float chromeEnd = bounds.y + kChromeHeight - c.onePx();
    const ProcRow* p = d.live ? d.row() : nullptr;
    if (!p) {
        const std::wstring text =
            d.key ? d.owner.name + L" has exited" : std::wstring(L"Select a process to see its details");
        c.text(text, Rect{head.x + 16, head.y, head.w - 100, head.h}, t.text2, Font::Subtitle);
        paintChildren(c);   // (the close button)
        c.hline(bounds.x, bounds.r(), chromeEnd, t.hairline);
        return;
    }
    const ProcIdentity& id = *p->id;
    float x = head.x + 14;
    if (const int image = d.cx.files.icon(id.path, id.packageFullName)) {
        c.image(image, Rect{x, head.y + 11, 16, 16});
        x += 24;
    }
    const float nameWidth = c.textWidth(id.name, Font::Subtitle);
    c.text(id.name, Rect{x, head.y, nameWidth + 2, head.h}, t.text, Font::Subtitle);
    x += nameWidth + 12;
    const wchar_t* const dot = L"   \u2022   ";
    std::wstring sub = format(L"PID %u", id.pid);
    if (const std::wstring& description = d.cx.files.facts(id.path, id.packageFullName).description;
        !description.empty())
        sub += dot + description;
    if (p->flags & PF_NotResponding)
        sub += std::wstring(dot) + L"Not responding";
    else if (p->flags & PF_Suspended)
        sub += std::wstring(dot) + L"Suspended";
    if (!d.page(d.tab).incomplete.empty()) sub += dot + d.page(d.tab).incomplete;
    c.text(sub, Rect{x, head.y + 1, std::max(0.f, head.r() - kButtonsWidth - x), head.h}, t.text2, Font::Body);

    if (d.tab == DetailTab::Overview) {
        const std::wstring values[kGraphs] = {fmtPct(p->cpu), fmtBytes(p->privateWs), fmtRate(p->ioRate()),
                                              fmtPct(p->gpu)};
        for (int i = 0; i < kGraphs; ++i) {
            const Rect& g = d.graphRects[i];
            c.text(kGraphInfo[i].name, Rect{g.x, g.y, g.w / 2, 18}, t.text2, Font::Small);
            c.text(values[i], Rect{g.x + g.w / 2, g.y, g.w / 2, 18}, t.text, Font::SmallBold, Align::Right);
        }
        c.vline(d.grid(DetailTab::Overview)->bounds.x - c.onePx(), d.content.y, d.content.b(), t.hairline);
    }
    paintChildren(c);
    c.hline(bounds.x, bounds.r(), chromeEnd, t.hairline);

    // What a tab says instead of rows while it is being read, or when it could not be.
    // (A live tab that is read again with every sample does not say so each time.)
    const Impl::Page& page = d.page(d.tab);
    const bool loading = page.loading && !page.loaded;
    const std::wstring message = loading ? std::wstring(L"Loading\u2026") : page.error;
    const Grid* list = d.grid(d.tab);
    if (list->total() == 0 && !message.empty()) {
        // In the place where the list itself says that there is nothing in it, and instead of that.
        Rect body = d.content;
        body.takeTop(list->table->headerHeight());
        body.h = std::min(body.h, 120.f);
        c.fill(body, t.surface);
        c.text(message, body.inset(20, 0), loading ? t.text2 : t.critical, Font::Body, Align::Center);
    }
}

bool DetailPane::onKey(const KeyEvent& e) {
    if (e.vk == VK_ESCAPE) {
        if (onClose) onClose();
        return true;
    }
    if (e.vk == VK_F5) impl_->reload();   // also let the global refresh run
    return false;
}

}   // namespace app
