#include "app/mainwindow.h"

#include <cmath>
#include <tuple>

#include "app/dialogs.h"
#include "app/mainwindow_background.h"
#include "app/mainwindow_frame.h"
#include "app/mainwindow_placement.h"
#include "app/readout.h"
#include "app/rescue.h"
#include "app/seams.h"
#include "core/process_launch.h"
#include "ui/canvas_context.h"

namespace app {

using namespace tw;
using ui::KeyEvent;
using ui::PromptParams;
using ui::showPrompt;
using ui::Widget;

namespace {

constexpr UINT kTickMs = 250;      // following the taskbar, progress texts, the summon follow-up
constexpr UINT kSaveMs = 3000;     // settings that have changed are written this often
constexpr UINT kWatchMs = 15000;   // has another build been installed? is the trace still running?
// Icons, file descriptions and signatures arrive one at a time, hundreds of them after start-up. One
// frame for each would be hundreds of frames; they are shown together, eight times a second.
constexpr UINT kFactsMs = 120;
constexpr DWORD kSessionEndGraceMs = 1000;   // Windows does not wait long for a program at the end of the session
constexpr DWORD kTrayGraceMs = 400;          // long enough to take the icon away, short enough not to notice

constexpr double kCoveredRefresh = 3.5;   // seconds between pictures while another window hides ours
constexpr float kIconSize = 16;           // of the icons in the lists (DIPs)

// Failing pages, counted in samples.
constexpr u64 kRetryAfter = 3;   // times the number of failures so far
constexpr int kMostFailures = 3;
constexpr u64 kFaultForgotten = 120;   // a page that has worked for this long starts counting afresh

// The session's display is on (1), off (0) or dimmed (2). (GUID_SESSION_DISPLAY_STATUS of the Windows
// SDK, which only declares it.)
constexpr GUID kSessionDisplayStatus = {0x2b84c20e, 0xad23, 0x4ddf, {0x93, 0xdb, 0x05, 0xff, 0xbd, 0x7e, 0xfc, 0xa5}};

// Maximized, but without taking the focus. No show command does both (SW_SHOWMAXIMIZED activates,
// SW_SHOWNOACTIVATE restores): the window is put into that state first and then shown as it is.
void showMaximizedQuietly(HWND w) {
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) {
        ShowWindow(w, SW_SHOWNOACTIVATE);
        return;
    }
    // A maximized window overhangs the work area by its frame, which is thereby out of sight.
    const UINT dpi = GetDpiForWindow(w);
    const int frame = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    RECT r = mi.rcWork;
    InflateRect(&r, frame, frame);
    SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) | WS_MAXIMIZE);
    SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    ShowWindow(w, SW_SHOWNA);
}

}   // namespace

// ================================================================ setting up
MainWindow::MainWindow(App& app, BackgroundServices& services)
    : HeldContext{PageContext{*this, app, *app.series, app.files, app.opt, app.settings, app.run, app.work, app.tracer,
                              app.procHistory,
                              [&app] {
                                  return app.startTracing();
                              }}},
      ui::Window(app.graphics), app_(app), services_(services) {}

MainWindow::~MainWindow() {
    // Usually the native window is gone long before (see onDestroyed). A run that ends without closing it
    // has it go here, while every part it might still send a message to is there.
    if (hwnd()) DestroyWindow(hwnd());
    *alive_ = false;
    app_.files.onUpdated = nullptr;
}

const OtherCopy* MainWindow::otherCopy() const {
    return instance_ ? instance_->beside() : nullptr;
}

void MainWindow::setAttendant(std::unique_ptr<WindowAttendant> attendant) {
    attendant_ = std::move(attendant);
}

bool MainWindow::startTimer(UINT_PTR id, UINT ms) {
    if (hwnd() && SetTimer(hwnd(), id, ms, nullptr)) return true;
    if (!timerRefused_) {
        timerRefused_ = true;
        toast(L"Windows could not provide a timer: some things will happen late, or not at all", true);
    }
    return false;
}

bool MainWindow::init(bool show, bool activate) {
    App& a = app_;
    Params p;
    p.title = L"Task Warden" + a.titleMark +
              (a.run.rescueChild ? L" - rescue screen"
               : a.run.elevated  ? L" (Administrator)"
                                 : L"");
    p.width = 1300;
    p.height = 820;
    p.minWidth = 760;
    p.minHeight = 560;
    p.show = false;
    p.onStage = [](const wchar_t* stage) {
        startupMark(std::wstring(L"  ") + stage);
    };
    ui::Window::setZoom(a.opt.zoomPercent / 100.f);
    if (!create(p)) return false;
    startupMark(L"window created");
    setThemeMode(a.opt.themeMode);
    startupMark(L"theme applied");
    fitIconSize();
    a.files.onUpdated = [this] {
        contentChanged();   // what the lists would draw is different from this moment, whenever the frame comes
        if (factsPending_ || !hwnd()) return;
        factsPending_ = startTimer(timer::Facts, kFactsMs);
        if (!factsPending_) invalidate();
    };

    buildPages();
    startupMark(L"pages built");

    // Explorer tells every window when it has started. It runs without administrator rights, and
    // Windows does not pass such a message on to a window that has them unless that window agrees.
    // (Should it not get here all the same, the icon comes back with its next change: see TrayIcon::show.)
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreated_) ChangeWindowMessageFilterEx(hwnd(), taskbarCreated_, MSGFLT_ALLOW, nullptr);
    tray_.attach(hwnd());
    lastIntervalMs_ = a.opt.refreshMs > 0 ? a.opt.refreshMs : 1000;

    // The rescue screen is for ending something: it always opens on the process list.
    if (a.run.rescueChild || !showPage(a.settings.get(setting::page))) showProcesses();
    if (a.opt.alwaysOnTop) SetWindowPos(hwnd(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    installWatch_.look();
    lookUpBootCapture();
    watchDisplay();
    if (a.run.onDesktop()) {
        startTimer(timer::Watch, kWatchMs);
        startTimer(timer::Save, kSaveMs);
    }
    createReadouts();
    a.announceSamplesTo(hwnd());   // (the sampler has been running since the program started: there may be one already)
    showFirstTime(show, activate);
    syncTick();
    startupMark(L"window shown");
    return true;
}

void MainWindow::buildPages() {
    auto root = std::make_unique<RootView>(*this);
    root_ = root.get();
    named_ = makePages(context_);
    std::vector<std::unique_ptr<Page>> made = std::exchange(named_.pages, {});
    for (size_t i = 0; i < made.size(); ++i) {
        PageSlot slot;
        slot.page = made[i].get();
        slot.place = slot.page;
        slot.spare = std::make_unique<Widget>();
        slot.entry = named_.made[i];
        slot.name = slot.page->name();
        slot.glyph = slot.page->glyph();
        slot.page->setVisible(false);
        root_->addChild(std::move(made[i]));
        slots_.push_back(std::move(slot));
    }
    processesAt_ = indexOf(processesPage());
    root_->build();
    root_->notice->onRetry = [this] {
        retryCurrentPage();
    };
    setRoot(std::move(root));
}

// Have Windows tell us when the display is switched off or on: nobody looks at a picture then.
void MainWindow::watchDisplay() {
    if (!app_.run.onDesktop()) return;
    // (It is the power service that is asked: not on this thread. When it refuses, the display counts as on.)
    app_.workers->run([window = hwnd()] {
        RegisterPowerSettingNotification(window, &kSessionDisplayStatus, DEVICE_NOTIFY_WINDOW_HANDLE);
    });
}

// The taskbar readout and the overlay: windows outside this one.
void MainWindow::createReadouts() {
    try {
        readouts_ = std::make_unique<Readouts>(app_.graphics, hwnd(), app_.may.readouts, app_.settings);
        readouts_->onOpen = [this] {
            openFromOutside();
        };
        readouts_->onAskPingHost = [this] {
            askPingHost();
        };
        readouts_->onMessage = [this](const std::wstring& text, bool error) {
            toast(text, error);
        };
    } catch (const std::bad_alloc&) {
        readouts_.reset();   // an extra; the program runs without it
    }
}

void MainWindow::showFirstTime(bool show, bool activate) {
    if (app_.run.rescueChild) {
        if (!show) return;
        // The only window on its desktop: use all of it.
        ShowWindow(hwnd(), SW_SHOWMAXIMIZED);
        SetForegroundWindow(hwnd());
        toast(L"Rescue screen. Your programs are still running. Esc returns to your desktop.");
        return;
    }
    if (app_.run.offScreen) return;   // (stays hidden: whoever has it drawn gives it a size)
    // Where it was the last time, or as near to that as is within reach now. Also when it starts
    // hidden: that is where it opens later, and what is saved until then.
    const auto saved = readPlacement(app_.settings.get(setting::window));
    const bool maximized = saved && saved->maximized;
    const bool quietly = maximized && !activate;
    const int how = !show || quietly ? SW_HIDE
                    : maximized      ? SW_SHOWMAXIMIZED
                    : activate       ? SW_SHOWNORMAL
                                     : SW_SHOWNOACTIVATE;
    if (saved)
        restorePlacement(saved->normal, how);
    else
        ShowWindow(hwnd(), how);
    if (!show)
        maximizeWhenShown_ = maximized;
    else if (quietly)
        showMaximizedQuietly(hwnd());
    placementKnown_ = true;
}

// ================================================================ pages
int MainWindow::pageIndex(std::wstring_view name) const {
    for (int i = 0; i < pageCount(); ++i)
        if (equalsI(pageName(i), name)) return i;
    return -1;
}

bool MainWindow::showPage(std::wstring_view name) {
    const int i = pageIndex(name);
    showPage(i);
    return i >= 0;
}

void MainWindow::showPage(int index) {
    if (index < 0 || index >= pageCount() || index == current_) return;
    if (Page* old = currentPage()) guarded(old, [&] { old->onHidden(); });
    current_ = index;
    syncPages();
    app_.settings.set(setting::page, pageName(index));
    if (Page* p = currentPage()) guarded(p, [&] { p->onShown(); });
    if (Page* p = currentPage()) {   // (it may have failed at being shown)
        syncSearchBox(*p);
        if (Widget* f = p->defaultFocus()) setFocus(f);
    }
    root_->pageChanged();
    invalidate();
}

void MainWindow::syncSearchBox(Page& p) {
    root_->search->placeholder = p.filterPlaceholder();
    root_->search->setText(p.filterText());
}

// The process list; the first page there is when it could not be built (short of memory, say).
void MainWindow::showProcesses() {
    if (processesAt_ >= 0)
        showPage(processesAt_);
    else if (current_ < 0)
        showPage(0);
}

int MainWindow::indexOf(const Page* p) const {
    const auto at = std::find_if(slots_.begin(), slots_.end(), [&](const PageSlot& s) { return p && s.page == p; });
    return at == slots_.end() ? -1 : (int)(at - slots_.begin());
}

void MainWindow::goToProcess(u32 pid) {
    showProcesses();
    if (Page* list = processesPage(); list && currentPage() == list)
        guarded(list, [&] { processes()->selectPid(pid); });
}

void MainWindow::selectWhenListed(const std::wstring& typed) {
    if (processesAt_ < 0 || typed.empty()) return;
    if (!app_.snap) {
        selectTyped_ = typed;
        return;
    }
    const std::vector<const ProcRow*> found = resolveTargets(*app_.snap, typed);
    if (found.empty())
        toast(L"There is no process " + typed.substr(0, 60), true);
    else if (Page* list = processesPage())
        guarded(list, [&] { processes()->selectPid(found.front()->pid()); });
}

void MainWindow::goToService(const std::wstring& name) {
    if (!named_.services) return;
    goToPage(named_.services);
    applyFilter(name);
}

void MainWindow::goToPerformance(DeviceType device) {
    Page* p = dynamic_cast<Page*>(named_.devices);
    goToPage(p);
    if (p && currentPage() == p) guarded(p, [&] { named_.devices->selectDevice(device); });
}

// ---------------------------------------------------------------- pages that fail
template <class F>
bool MainWindow::guarded(Page* p, F call) {
    std::wstring what;
    try {
        call();
        return true;
    } catch (const std::bad_alloc&) {
        return false;   // out of memory is Windows' problem, not the page's: the next time it may fit
    } catch (const std::exception& e) {
        what = widen(e.what());
    } catch (...) {
        what = L"an unknown error";
    }
    pageFailed(p, what);
    return false;
}

void MainWindow::pageFailed(Page* p, const std::wstring& what) {
    const int index = indexOf(p);
    if (index < 0) return;   // (it is out already: it failed once more further up in the same call)
    PageSlot& s = slots_[(size_t)index];
    takeOut(s);
    if (samples_ - s.lastAt > kFaultForgotten) s.failures = 0;
    ++s.failures;
    s.stopped = s.failures >= kMostFailures;
    s.lastAt = samples_;
    s.retryAt = samples_ + kRetryAfter * (u64)s.failures;
    s.what = what.substr(0, 200);
    syncPages();
    if (s.stopped)
        toast(s.name + L" ran into a problem and has stopped updating: " + s.what, true);
    else if (s.failures == 1)
        toast(s.name + L" ran into a problem and is tried again: " + s.what, true);
}

// From here on nothing leads to the page any more. It is destroyed when the call from Windows that is
// under way has returned: the page may be further up in it.
void MainWindow::takeOut(PageSlot& s) {
    Page* const old = std::exchange(s.page, nullptr);
    unname(old);
    Widget* const empty = s.spare.get();
    empty->setVisible(false);
    try {
        root_->replaceChild(old, std::move(s.spare));
        s.place = empty;
    } catch (const std::bad_alloc&) {
        // no memory even for that: it stays where it is, out of sight, until there is a new one
        old->setVisible(false);
    }
}

// The page is not one that others can go to any more.
void MainWindow::unname(const Page* p) {
    if (processesPage() == p) named_.processes = nullptr;
    if (dynamic_cast<Page*>(named_.devices) == p) named_.devices = nullptr;
    if (named_.services == p) named_.services = nullptr;
    if (named_.history == p) named_.history = nullptr;
}

void MainWindow::syncPages() {
    const PageSlot* shown = current_ >= 0 && current_ < pageCount() ? &slots_[(size_t)current_] : nullptr;
    for (PageSlot& s : slots_)
        if (s.page) s.page->setVisible(&s == shown);   // (one that goes gives up the keyboard and the mouse)
    const bool out = shown && !shown->page;
    root_->notice->setVisible(out);
    if (out) {
        root_->notice->set(shown->name + (shown->stopped ? L" has stopped" : L" ran into a problem"),
                           (shown->stopped ? L"It failed several times and is no longer retried. It reported: "
                                           : L"Retrying in a moment. It reported: ") +
                               shown->what);
    }
    relayout();
}

// Makes a new page for one that was taken out, in its place. It begins the way every page does at the
// start of the program, with what the settings say.
void MainWindow::rebuildPage(PageSlot& s, const std::shared_ptr<const Snapshot>& snap) {
    auto spare = std::make_unique<Widget>();
    std::unique_ptr<Page> fresh = makePage(context_, s.entry, named_);
    if (!fresh) {   // (makePage has said why)
        s.stopped = true;
        s.what = L"it could not be built anew";
        syncPages();
        return;
    }
    Page* const p = fresh.get();
    p->setVisible(false);
    // (Out of memory at this point, the new page is gone again. Nobody must be led to it then.)
    const auto names = std::tuple(named_.processes, named_.devices, named_.services, named_.history);
    unname(p);
    root_->replaceChild(s.place, std::move(fresh));
    std::tie(named_.processes, named_.devices, named_.services, named_.history) = names;
    s.page = p;
    s.place = p;
    s.spare = std::move(spare);
    s.stopped = false;
    ++s.built;
    const bool shown = p == currentPage();
    if (shown) syncPages();   // (a page that is not visible would not look at the sample)
    const bool works = guarded(p, [&] {
        if (shown) p->onShown();
        p->onSnapshot(snap);
    });
    if (!works) return;
    if (shown) {
        syncSearchBox(*p);
        if (!focus()) setFocus(p->defaultFocus());   // (what had the keyboard has gone with the old page)
    }
    toast(s.name + L" is working again");
}

void MainWindow::retryCurrentPage() {
    if (current_ < 0 || currentPage() || !app_.snap) return;
    PageSlot& s = slots_[(size_t)current_];
    s.failures = 0;
    rebuildPage(s, app_.snap);
}

// ================================================================ what pages ask for
void MainWindow::pickSaveFile(const SaveAs& what, std::function<void(const std::wstring&)> done) {
    app::pickSaveFile(app_, *this, what, std::move(done));
}

void MainWindow::shellAction(std::function<std::wstring()> action, std::function<void()> onSuccess,
                             std::function<void()> always) {
    app_.shellAction(std::move(action), std::move(onSuccess), std::move(always));
}

void MainWindow::setResolveAddresses(bool on) {
    app_.opt.resolveAddresses = on;
    optionsChanged();
}

// ================================================================ the search box and the global controls
void MainWindow::focusSearch(wchar_t initial) {
    setFocus(root_->search);
    if (initial)
        root_->search->setText(root_->search->text() + initial, true);
    else
        root_->search->selectAll();
}

void MainWindow::setSearchText(const std::wstring& text) {
    // a page may have changed what its box filters
    if (Page* p = currentPage()) root_->search->placeholder = p->filterPlaceholder();
    root_->search->setText(text);
}

void MainWindow::applyFilter(const std::wstring& text) {
    setSearchText(text);
    if (Page* p = currentPage()) guarded(p, [&] { p->onFilter(text); });
}

void MainWindow::setRefreshInterval(int ms) {
    if (ms > 0) lastIntervalMs_ = ms;
    app_.opt.refreshMs = ms;
    app_.opt.store(app_.settings);
    app_.sampler.setInterval((u32)ms);
    tellPagesOfOptions();   // (a page may sample something itself, at the same speed)
    root_->syncButtons();
    updateTray();
}

void MainWindow::togglePause() {
    setRefreshInterval(app_.opt.refreshMs > 0 ? 0 : lastIntervalMs_);
    toast(app_.opt.refreshMs > 0 ? L"Updates resumed" : L"Updates paused");
}

void MainWindow::setAlwaysOnTop(bool on) {
    app_.opt.alwaysOnTop = on;
    app_.opt.store(app_.settings);
    if (!SetWindowPos(hwnd(), on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE))
        toast(L"Windows did not change the order of the windows: " + errorMessage(GetLastError()), true);
    root_->syncButtons();
}

void MainWindow::runNewTask() {
    // (Without the tick a program gets the user's ordinary rights, also from a copy with more.)
    PromptParams ask;
    ask.title = L"Run new task";
    ask.message = L"Type the name of a program, folder, document or internet resource to open.";
    ask.okText = L"Run";
    ask.checkboxText = L"Run with administrative privileges";
    ask.onOk = [&app = app_](const std::wstring& text, bool asAdministrator) {
        // Launching can involve the shell, antivirus, an elevation prompt: never on the UI thread.
        app.shellAction([text, rights = asAdministrator
                                            ? LaunchRights::Administrator
                                            : LaunchRights::User] { return launch::run(text, rights).text; },
                        [&app] { app.refreshNow(); });
    };
    showPrompt(*this, std::move(ask));
}

void MainWindow::tellPagesOfOptions() {
    for (PageSlot& s : slots_)
        if (Page* p = s.page) guarded(p, [&] { p->onOptionsChanged(); });
}

// ---- zoom
void MainWindow::setZoomPercent(int percent) {
    percent = std::clamp(percent, setting::zoom.min, setting::zoom.max);
    if (percent == app_.opt.zoomPercent) return;
    app_.opt.zoomPercent = percent;
    ui::Window::setZoom(percent / 100.f);
    optionsChanged();
    toast(format(L"Zoom %d%%", percent));
}

void MainWindow::stepZoom(int direction) {
    const int now = app_.opt.zoomPercent;
    int next = now;
    if (direction > 0) {
        for (int step : kZoomSteps)
            if (step > now) {
                next = step;
                break;
            }
    } else {
        for (int step : kZoomSteps)
            if (step < now) next = step;
    }
    setZoomPercent(next);
}

void MainWindow::optionsChanged() {
    app_.opt.store(app_.settings);
    app_.opt.applyToToolkit();
    {
        // The history keeps files only where it was given a folder (see App::Leave::historyFiles).
        ProcessHistory::Config hc = app_.procHistory.config();
        hc.keepOnDisk = !hc.dir.empty() && app_.opt.historyOnDisk;
        hc.keepDays = (u32)app_.opt.historyDays;
        app_.procHistory.configure(hc);
    }
    tellPagesOfOptions();
    root_->syncButtons();
    if (app_.opt.showTrayIcon)
        updateTray();
    else
        tray_.remove();
    relayout();
    syncTick();
}

void MainWindow::openFromOutside() {
    stayInFront();
    showNow();
    SetForegroundWindow(hwnd());
}

void MainWindow::askPingHost() {
    if (!readouts_) return;
    if (!app_.run.offScreen) openFromOutside();   // the question is asked in this window
    PromptParams ask;
    ask.title = L"Ping host";
    ask.message = L"Host name or address to ping.";
    ask.initial = readouts_->opt.pingHost;
    ask.okText = L"Use";
    ask.onOk = [this](const std::wstring& host, bool) {
        if (!plausibleHost(host)) {
            toast(L"Not a host name or an address", true);
            return;
        }
        if (!readouts_) return;
        ReadoutOptions next = readouts_->opt;
        next.pingHost = host;
        readouts_->setOptions(next);
    };
    showPrompt(*this, std::move(ask));
}

// ================================================================ being seen
void MainWindow::showNow() {
    if (maximizeWhenShown_) {
        maximizeWhenShown_ = false;
        ShowWindow(hwnd(), SW_SHOWMAXIMIZED);
    } else {
        ShowWindow(hwnd(), SW_SHOW);
        if (IsIconic(hwnd())) ShowWindow(hwnd(), SW_RESTORE);
    }
    cameIntoView();
}

void MainWindow::summon(HWND wasInFront) {
    summoner_.summon(wasInFront);
    syncTick();
}

OnScreen MainWindow::onScreenProbe() {
    UpdateWindow(hwnd());   // what is on the screen should be our current frame
    return compareWithScreen(hwnd(), canvas());
}

void MainWindow::openRescueScreen() {
    if (app_.run.rescueChild) return;   // already there
    rescue::Opening how;
    how.selectPid = summoner_.handOver();   // the program that was in the way, if we know it, is selected there too
    how.safeGraphics = graphics().safeGraphics();
    how.recover = recoveryRung();
    how.arguments = app_.rescueArguments;
    // (on the thread that has watched over it; what is posted runs only while there is this window)
    how.closed = [this](const std::wstring& problem) {
        ui::Window::postMain([this, problem] {
            app_.refreshNow();
            toast(problem.empty() ? std::wstring(L"Back from the rescue screen") : problem, !problem.empty());
        });
    };
    rescue::open(std::move(how), app_.workers);
}

// Is there somebody who could see the window? Not when it is hidden or minimized, when the display is
// off, or when the user is looking at another desktop: the computer is locked, the session
// disconnected, a question for administrator rights is on the screen. (The copy on the rescue
// screen draws its first pictures before its desktop is the one shown.)
bool MainWindow::onScreen() const {
    if (app_.run.offScreen) return true;
    if (!IsWindowVisible(hwnd()) || IsIconic(hwnd())) return false;
    return app_.run.rescueChild || (displayOn_ && onInputDesktop());
}

// On screen: full speed. Not on screen: let Windows save power on us.
void MainWindow::setInteractive(bool on) {
    if (on == interactive_) return;
    interactive_ = on;
    tw::setInteractive(on);
}

// The window is in front of the user's eyes (again): full speed at once, not only from the next
// sample on, and the latest figures in every view.
void MainWindow::cameIntoView() {
    setInteractive(true);
    covered_ = false;
    if (!viewsCurrent_ && !frozen_ && app_.snap && !IsIconic(hwnd())) {
        viewsCurrent_ = true;
        deliver(app_.snap, Recipients::CatchUp);
        invalidate();
    }
    if (!ticking_) ticking_ = startTimer(timer::Tick, kTickMs);   // (whether it goes on is decided at the first tick)
}

// ================================================================ samples
// Samples arrive as posted messages, which Windows hands out before mouse and keyboard input, before
// painting and before timers. On a machine so busy that applying one takes as long as the time
// between two, the next is always there already: applied at once, one after the other, the window
// would never again paint or take a click. So input and painting get their turn between two of
// them: Windows hands out a paint message only when no input is waiting, and a timer message only
// when neither is, so either of those is the sign that they have had it (see onRendered and
// onMessage). One sample waits at most, always the latest: the sampler replaces it.
void MainWindow::onSampleReady() {
    if (!servedSinceSample_ && startTimer(timer::Sample, USER_TIMER_MINIMUM)) {
        sampleWaiting_ = true;
        return;
    }
    sampleWaiting_ = false;
    servedSinceSample_ = false;
    applySnapshot(app_.takeSample());
}

void MainWindow::onRendered() {
    servedSinceSample_ = true;
    if (sampleWaiting_ && PostMessageW(hwnd(), msg::Snapshot, 0, 0)) {   // (not here, in the middle of a paint)
        sampleWaiting_ = false;
        KillTimer(hwnd(), timer::Sample);
    }
    // The window looks different when Windows has no drawing objects left for it: say why, and when it is over.
    if (const bool plain = graphics().safeGraphicsByFailure(); plain != plainDrawing_) {
        plainDrawing_ = plain;
        toast(plain ? L"Windows is out of drawing resources: using the built-in font." : L"Drawing resources are back.",
              plain);
    }
    if (timelineStage_ >= 2) return;
    if (timelineStage_ == 0) {
        timelineStage_ = 1;
        startupMark(format(L"first frame on screen (drawn in %.1f ms)", frameStats().lastMs));
        // the copy watching over us may switch the user to this desktop now
        if (app_.run.rescueChild) rescue::childOnScreen();
    }
    if (app_.snap) {
        timelineStage_ = 2;
        startupMark(format(L"first frame with data (drawn in %.1f ms)", frameStats().lastMs));
        resetFrameStats();   // from here on the statistics describe steady-state frames
    }
}

void MainWindow::applySnapshot(std::shared_ptr<const Snapshot> snap) {
    // (one in which the kernel gave no process list says nothing: the last one stays)
    if (!snap || !snap->valid) return;
    App& a = app_;
    if (!a.snap) {
        // (With what taking it cost, part by part: on a machine that is starved, this is where to look.)
        const SampleTiming& took = snap->timing;
        startupMark(format(L"first sample received (%zu processes; taking it: %.0f ms - the kernel's list %.0f, system "
                           L"figures %.0f, windows %.0f, the processes %.0f, names and services %.0f)",
                           snap->procs.size(), took.total, took.query, took.system, took.windows, took.processes,
                           took.lookups));
    }
    a.snap = snap;
    a.series->push(*snap, a.opt.refreshMs);
    if (a.sampleOnUiThread) a.procHistory.onSnapshot(*snap);   // (otherwise the sampler's thread has done it)
    ++samples_;
    applyBudget(snap->sys);

    // Not on screen: keep the history and the tray meter current, but skip rebuilding views nobody
    // can see. Behind another program's window is most likely the same thing, but not surely (see
    // hiddenBehind): then the picture is still brought up to date now and then. When we are
    // uncovered the next sample brings it up to date, when we are activated that happens at once.
    const bool seen = onScreen();
    const bool inFront = GetForegroundWindow() == hwnd();
    covered_ = seen && a.run.onDesktop() && !inFront && hiddenBehind(hwnd());
    setInteractive(seen && !covered_);
    const bool draw = seen && (!covered_ || monotonicSeconds() - deliveredAt_ >= kCoveredRefresh);
    // Holding Ctrl keeps the lists still (rows stop moving under the pointer while you pick one);
    // graphs and counters in the status bar keep running, and the views catch up on release.
    const bool hold = draw && inFront && GetKeyState(VK_CONTROL) < 0;
    if (hold != frozen_) {
        frozen_ = hold;
        root_->invalidate();
    }
    viewsCurrent_ = draw && !hold;
    deliver(snap, viewsCurrent_ ? Recipients::All : Recipients::Background);
    if (!selectTyped_.empty()) selectWhenListed(std::exchange(selectTyped_, {}));
    summoner_.onSample(*snap);
    updateTray();
    if (readouts_) readouts_->onSnapshot(*snap);   // (they show while this window is hidden, too)
    // Nobody can see the window: no frame is asked for. But what it would show has changed (the graphs
    // have a sample more), so a frame that something else asks for meanwhile - a list that is scrolled
    // behind another window - must be drawn whole, not made in place from the old picture.
    if (draw)
        invalidate();
    else
        contentChanged();
    syncTick();
    if (!ticking_ && tickWanted()) onTick();   // Windows has no timer for us: this has to do
}

// How much can we afford? Spend freely when the machine has capacity, shed extras when it has not.
void MainWindow::applyBudget(const SystemStats& sys) {
    const u64 commitFree = sys.mem.commitLimit > sys.mem.commitUsed ? sys.mem.commitLimit - sys.mem.commitUsed : 0;
    const Budget now = updateBudget(sys.mem.usedPct, commitFree, sys.mem.commitLimit, sys.cpu.usage), was = lastBudget_;
    if (now == was) return;
    lastBudget_ = now;
    // With memory gone, the libraries of Windows that the program can do without are left alone, as they are
    // after a crash: more than one of them falls over when it cannot have memory itself (the Task Scheduler's
    // has, with an access violation), and what it would have shown is not what is needed now.
    setEssentialsOnly(now == Budget::Survival || recoveryRung() != RecoveryRung::Everything);
    if (now <= Budget::Lean && was > Budget::Lean)
        toast(now == Budget::Survival ? L"Windows is out of memory: essentials only."
                                      : L"Windows is low on memory: icons and other extras are paused.",
              true);
    else if (now > Budget::Lean && was <= Budget::Lean)
        toast(L"Memory is available again.");
    root_->invalidate();
}

void MainWindow::deliver(const std::shared_ptr<const Snapshot>& snap, Recipients to) {
    if (to != Recipients::Background) deliveredAt_ = monotonicSeconds();
    for (PageSlot& s : slots_) {
        Page* const p = s.page;
        if (!p) {
            if (!s.stopped && samples_ >= s.retryAt) rebuildPage(s, snap);
            continue;
        }
        if (to != Recipients::All && p->wantsSnapshotsWhileHidden() != (to == Recipients::Background)) continue;
        guarded(p, [&] {
            if (attendant_) attendant_->onSample((int)(&s - slots_.data()));
            p->onSnapshot(snap);
        });
    }
}

// ================================================================ the notification area
void MainWindow::updateTray() {
    const App& a = app_;
    if (!a.may.trayIcon || !a.opt.showTrayIcon) return;
    TrayIcon::Reading r;
    r.paused = a.opt.refreshMs <= 0;
    if (a.snap) {
        r.known = true;
        r.cpuPct = a.snap->sys.cpu.usage;
        r.memPct = a.snap->sys.mem.usedPct;
    }
    tray_.show(r);
}

void MainWindow::onTrayMessage(WPARAM wp, LPARAM lp) {
    POINT at{};
    switch (tray_.interpret(wp, lp, at)) {
        case TrayIcon::Event::Select:
            if (IsWindowVisible(hwnd()) && !IsIconic(hwnd()) && GetForegroundWindow() == hwnd())
                ShowWindow(hwnd(), app_.opt.minimizeToTray ? SW_HIDE : SW_MINIMIZE);
            else
                openFromOutside();
            break;
        case TrayIcon::Event::Menu:
            stayInFront();
            showTrayMenu(at);
            break;
        case TrayIcon::Event::None: break;
    }
}

// ================================================================ what is kept
void MainWindow::savePlacement() {
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (!placementKnown_ || !hwnd() || !GetWindowPlacement(hwnd(), &wp)) return;
    const bool maximized = maximizeWhenShown_ || wp.showCmd == SW_SHOWMAXIMIZED ||
                           (wp.showCmd == SW_SHOWMINIMIZED && (wp.flags & WPF_RESTORETOMAXIMIZED));
    app_.settings.set(setting::window, placementText({wp.rcNormalPosition, maximized}));
}

// (Settings::save hands the file to a thread of its own; what is still on its way at the end of the
// program is waited for by App::shutdown.)
void MainWindow::saveAll() {
    savePlacement();
    for (PageSlot& s : slots_)
        if (Page* p = s.page) guarded(p, [&] { p->saveState(); });
    app_.opt.store(app_.settings);
    app_.settings.save();
}

// ================================================================ messages
bool MainWindow::onMessage(UINT message, WPARAM wp, LPARAM lp, LRESULT& result) {
    // (here as well as in the message loop: while the window is resized or a menu is open, Windows
    // runs a loop of its own)
    heartbeat();
    if (message == taskbarCreated_ && taskbarCreated_) {
        if (app_.opt.showTrayIcon && app_.may.trayIcon) tray_.explorerRestarted();
        return false;
    }
    noteInput(message, wp);
    result = 0;
    switch (message) {
        case msg::Summon: summon(); return true;
        case msg::Snapshot: onSampleReady(); return true;
        case msg::Tray: onTrayMessage(wp, lp); return true;
        case WM_HOTKEY:   // the overlay's hotkey (the only one this program registers)
            stayInFront();
            return readouts_ && readouts_->onHotkey((int)wp);
        case WM_TIMER: servedSinceSample_ = true; return onTimer((UINT_PTR)wp);
        case WM_SYSCOMMAND:
            // An ALT press made to take the foreground must not open the window menu.
            return (wp & 0xFFF0) == SC_KEYMENU && summoner_.pressedAlt(monotonicSeconds());
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) {
                summoner_.onDeactivated(monotonicSeconds());
                return false;
            }
            stayInFront();
            if (!IsIconic(hwnd())) cameIntoView();
            return false;
        case WM_MOUSEWHEEL:
            // Ctrl with the wheel zooms. (A touchpad sends fractions of a notch: they are added up.)
            if ((GET_KEYSTATE_WPARAM(wp) & (MK_CONTROL | MK_SHIFT)) != MK_CONTROL || GetKeyState(VK_MENU) < 0)
                return false;
            zoomWheel_ += GET_WHEEL_DELTA_WPARAM(wp);
            if (const int notches = zoomWheel_ / WHEEL_DELTA) {
                zoomWheel_ -= notches * WHEEL_DELTA;
                stepZoom(notches > 0 ? 1 : -1);
            }
            return true;
        case WM_SIZE: onSizeChanged(wp); return false;
        case WM_SHOWWINDOW:
            if (wp && !IsIconic(hwnd())) cameIntoView();
            return false;
        case WM_POWERBROADCAST:
            if (wp == PBT_POWERSETTINGCHANGE && lp)
                onDisplayPower(*reinterpret_cast<const POWERBROADCAST_SETTING*>(lp));
            return false;
        case WM_SETTINGCHANGE:
            if (readouts_ && lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0)
                readouts_->onColoursChanged();
            return false;
        case WM_ENDSESSION:
            if (wp) onSessionEnd();
            return false;
        default: return false;
    }
}

// Has anything from the user reached us since we were asked for? Mouse movement does not count
// (Windows invents it when a window appears under the pointer), and neither do the keys of
// Ctrl+Shift+Esc itself. (F10 comes as a key pressed with ALT does, which we may have pressed ourselves.)
void MainWindow::noteInput(UINT message, WPARAM wp) {
    const bool press =
        message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN || message == WM_MOUSEWHEEL;
    const bool key =
        (message == WM_KEYDOWN && wp != VK_CONTROL && wp != VK_SHIFT && wp != VK_ESCAPE && wp != VK_MENU) ||
        (message == WM_SYSKEYDOWN && wp == VK_F10);
    if (press || key) summoner_.userActed();
}

bool MainWindow::onTimer(UINT_PTR id) {
    if (attendant_ && attendant_->onTimer(id)) return true;
    switch (id) {
        case timer::Tick: onTick(); return true;
        case timer::Facts:
            KillTimer(hwnd(), timer::Facts);
            factsPending_ = false;
            invalidate();
            return true;
        case timer::Save:
            savePlacement();   // (moving the window changes no other setting)
            app_.settings.save();
            return true;
        case timer::Sample:
            KillTimer(hwnd(), timer::Sample);
            if (sampleWaiting_) onSampleReady();
            return true;
        case timer::Watch:
            installWatch_.look();
            services_.keepTracing();
            return true;
        default: return false;
    }
}

// Does anything need the tick? A hidden window without a readout has no use for being woken up four
// times a second.
bool MainWindow::tickWanted() {
    if (!app_.run.onDesktop() || app_.sampleOnUiThread || frozen_ || summoner_.needsTick()) return true;
    if (IsWindowVisible(hwnd()) && !IsIconic(hwnd())) return true;
    if (readouts_ && app_.may.readouts && (readouts_->opt.taskbar || readouts_->opt.overlay)) return true;
    Page* p = currentPage();
    return p && p->wantsSnapshotsWhileHidden();
}

void MainWindow::syncTick() {
    const bool wanted = tickWanted();
    if (wanted == ticking_ || !hwnd()) return;
    if (!wanted) KillTimer(hwnd(), timer::Tick);
    ticking_ = wanted && startTimer(timer::Tick, kTickMs);
}

void MainWindow::onTick() {
    App& a = app_;
    const double now = monotonicSeconds();
    if (a.run.rescueChild) rescue::childBeat();   // tells the copy watching over us that we still respond
    summoner_.onTick(now);
    if (a.sampleForgotten()) onSampleReady();
    // Windows could not give the sampler a thread of its own: sample here instead.
    if (a.sampleOnUiThread && a.opt.refreshMs > 0 && now >= nextUiSample_) {
        nextUiSample_ = now + a.opt.refreshMs / 1000.0;
        // (without waiting for account names, which come with a later sample then)
        applySnapshot(a.sampler.sample(false));
    }
    if (readouts_) readouts_->onTick();
    if (Page* p = currentPage(); p && (onScreen() || p->wantsSnapshotsWhileHidden())) guarded(p, [&] { p->onTick(); });
    // Ctrl released between samples: bring the views up to date straight away.
    if (frozen_ && GetKeyState(VK_CONTROL) >= 0) {
        frozen_ = false;
        cameIntoView();
        invalidate();
    }
    syncTick();
}

void MainWindow::onSizeChanged(WPARAM how) {
    if (how == SIZE_MINIMIZED) {
        if (app_.opt.minimizeToTray && tray_.canBringBack()) ShowWindow(hwnd(), SW_HIDE);
    } else if (IsWindowVisible(hwnd())) {   // (a hidden window gets its size, too)
        cameIntoView();
    }
}

void MainWindow::onDisplayPower(const POWERBROADCAST_SETTING& setting) {
    if (!IsEqualGUID(setting.PowerSetting, kSessionDisplayStatus) || setting.DataLength < sizeof(DWORD)) return;
    DWORD state = 1;
    memcpy(&state, setting.Data, sizeof(state));
    displayOn_ = state != 0;
    if (onScreen()) cameIntoView();
}

// The session is ending and Windows ends this process as soon as this returns: what an ordinary exit
// does has to happen here - above all the kernel trace session is closed (it would stay behind) and
// the history is written.
void MainWindow::onSessionEnd() {
    saveAll();
    tray_.remove();   // (Explorer is ending as well: not waited for)
    app_.shutdown(kSessionEndGraceMs);
    disarmCrashRecovery();   // being ended with the session is not a failure
}

void MainWindow::onInstallLooked(bool justReplaced) {
    if (!justReplaced) return;
    toast((waitingBuild() ? L"Task Warden " + buildText(*waitingBuild())
                          : std::wstring(L"Another build of Task Warden")) +
          L" has been installed. Restart to use it (Settings menu).");
    invalidate();
}

bool MainWindow::onAccelerator(const KeyEvent& e) {
    Page* p = currentPage();
    const int count = pageCount();
    if (e.mods.ctrl && !e.mods.alt) {
        if (e.vk >= '1' && e.vk <= '9') {
            showPage((int)(e.vk - '1'));
            return true;
        }
        switch (e.vk) {
            case VK_OEM_PLUS:
            case VK_ADD: stepZoom(1); return true;
            case VK_OEM_MINUS:
            case VK_SUBTRACT: stepZoom(-1); return true;
            case '0':
            case VK_NUMPAD0: setZoomPercent(setting::zoom.def); return true;
            case 'F':
            case 'E': focusSearch(); return true;
            case 'N': runNewTask(); return true;
            case VK_TAB:
                if (count > 0) showPage((current_ + (e.mods.shift ? count - 1 : 1)) % count);
                return true;
            case VK_NEXT:
                if (count > 0) showPage((current_ + 1) % count);
                return true;
            case VK_PRIOR:
                if (count > 0) showPage((current_ + count - 1) % count);
                return true;
        }
    }
    switch (e.vk) {
        case VK_F5:
            // The page first: some of what a page shows does not come with the samples.
            if (p) p->onCommand(e);
            app_.refreshNow();
            return true;
        case VK_F3: focusSearch(); return true;
        case VK_PAUSE: togglePause(); return true;
        case VK_ESCAPE:
            if (!root_->search->text().empty()) {
                root_->search->setText(L"", true);
                return true;
            }
            // back to the user's desktop
            if (app_.run.rescueChild && !hasOverlay() && !e.mods.ctrl && !e.mods.shift) {
                exitApp();
                return true;
            }
            break;
    }
    if (!p) return false;
    if (p->onCommand(e)) return true;
    // Nothing has keyboard focus (for example after clicking a toolbar control): navigation keys
    // belong to the page's main list.
    if (focus() || e.mods.alt) return false;
    Widget* list = p->defaultFocus();
    if (!list) return false;
    setFocus(list);
    return list->onKey(e);
}

bool MainWindow::onCloseRequest() {
    saveAll();
    // "Close button hides to the notification area": the window goes, the program stays, as long
    // as there is an icon there to bring it back with. (Ctrl+Shift+Esc brings it back as well.)
    const App& a = app_;
    if (!exiting_ && a.opt.closeToTray && a.opt.showTrayIcon && tray_.canBringBack() && a.run.onDesktop()) {
        ShowWindow(hwnd(), SW_HIDE);
        return false;
    }
    return true;
}

void MainWindow::exitApp() {
    exiting_ = true;
    PostMessageW(hwnd(), WM_CLOSE, 0, 0);
}

// The window is gone. The rest of an orderly end - stopping the sampler and the trace, writing the
// history and the settings - is App::shutdown, once the message loop has ended (see wWinMain).
void MainWindow::onDestroyed() {
    // whatever happens below: no window, no message loop
    const ScopeExit quit{[this] {
        PostQuitMessage(attendant_ ? attendant_->onDestroyed() : 0);
    }};
    if (app_.run.rescueChild) rescue::leave();   // take the user back to their desktop before anything else
    *alive_ = false;
    app_.announceSamplesTo(nullptr);
    app_.workers->end();   // background work gives up at its next step
    // (Each may run out of memory, and must not keep the other from being done.)
    try {
        tray_.removeForGood(kTrayGraceMs);
    } catch (const std::bad_alloc&) {}
    try {
        readouts_.reset();
    } catch (const std::bad_alloc&) {}
}

void MainWindow::onThemeChanged() {
    if (root_) root_->invalidate();
}

// The window came to another monitor, or the user has asked Windows for larger text: icons are read in
// the size they are drawn at.
void MainWindow::onScaleChanged() {
    fitIconSize();
}

void MainWindow::fitIconSize() {
    app_.files.setIconSize((int)std::ceil(kIconSize * scale()));
}

// (The menu opens where a click on its entry in the rail opens it.)
bool MainWindow::onMenuKey() {
    if (!root_) return false;
    showSettingsMenu(root_->settingsMenuPoint());
    return true;
}

void MainWindow::onToast(const std::wstring& text, bool error) {
    if (attendant_) attendant_->onToast(text, error);
}

}   // namespace app
