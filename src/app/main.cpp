// Task Warden's entry point: which of its forms this start of the program takes (a window, the rescue
// console, a change to what is installed, the watcher of another copy), the one copy per session, and
// the message loop. The order of the steps matters; run() has them in a row.
#include "app/application.h"
#include "app/mainwindow.h"
#include "app/mainwindow_background.h"

#include <exception>

#include "app/args.h"
#include "app/instance.h"
#include "app/messages.h"
#include "app/rescue_screen.h"
#include "app/seams.h"
#include "core/hardening.h"
#include "core/install_switches.h"
#include "core/process_token.h"
#include "core/rescue_console.h"
#include "ui/canvas_context.h"
#include "ui/widget_theme.h"

namespace app {

constinit Attendant* seam::attendant = nullptr;

namespace {

using tw::equalsI;
using tw::format;
using tw::Handle;
using tw::startupMark;

// Exit codes. (A program made for tests has more, from 3 on: src/hooks/app_script.h and app_run.cpp.)
constexpr int kDone = 0;
constexpr int kFailed = 1;
constexpr int kNotDone = 2;   // the command line was refused or not understood: nothing was done

constexpr DWORD kPredecessorMs = 8000;   // for the copy this one takes over from to be gone
// For background work to finish when the program is closed, before it is left behind. Short: work that
// waits for Explorer or a service on a machine that is starved does not come back for as long as the
// starving lasts, and the closed program would stand in the way of the next one all that time. What is
// cut off loses nothing (a recording that was being read stays where it is, a file that was being
// written is not put in its place).
constexpr u32 kExitGraceMs = 1500;
constexpr DWORD kTakeDownMs = 1000;   // for the window and the application to be taken down, once that work is over

// ================================================================ first things first
// A new process starts at normal priority; when every processor is taken by something more urgent
// (which is when a task manager is wanted) it gets one short turn every few seconds. The very first
// instructions of that turn step in front of everything that is not real-time, so the rest of
// start-up is not left waiting for the next turn. The whole process goes to High at the same time:
// see claimResources() for why every thread must. A start that turns out not to be a task manager
// steps back again.
void stepToFront() {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}
void stepBack() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
}

// The folder a program was started in stays in use for as long as it runs: it cannot be deleted, and
// a drive it is on cannot be taken out. This program may run for weeks. (The paths on its command
// line have been made absolute before this.)
void leaveStartFolder() {
    wchar_t system[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system, _countof(system));
    if (n && n < _countof(system)) SetCurrentDirectoryW(system);
}

Args readCommandLine() {
    std::vector<const wchar_t*> argv;   // taken apart by the C runtime: no need to load the shell for this
    for (int i = 1; __wargv && i < __argc; ++i)
        argv.push_back(__wargv[i]);
    if (!seam::attendant) return parseArgs(argv);
    Args args = parseArgs(argv, &seam::attendant->switches());
    if (args.refusal.empty()) args.refusal = seam::attendant->refusal(args);
    return args;
}

// ================================================================ forms without a window
// To whoever asked for it: what was done, and what went wrong. Once in the life of the process.
void report(const Args& args, const std::vector<std::wstring>& log, const std::wstring& error) {
    if (!args.machine.reportPipe.empty()) tw::setElevatedReportPipe(args.machine.reportPipe);
    tw::reportElevatedResult(log, error);
    if (seam::attendant) seam::attendant->report(log, error);
}

// Something on the command line keeps all of it from being carried out.
int refuse(const Args& args) {
    report(args, {}, args.refusal);
    // (A run that was to change something is started by another program, which has just been told.)
    if (!args.machine.asked() && !seam::attendant && tw::haveDll(L"user32.dll")) {
        const ui::ModernControls current;
        MessageBoxW(nullptr, args.refusal.c_str(), tw::product::kName, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
    }
    return kNotDone;
}

// --install, --uninstall, --taskmgr-only, --boot-capture: the work is done and the program ends. What
// was done is reported to the copy that asked for it (see reportElevatedResult).
int changeMachine(const Args& args) {
    if (!args.problem.empty()) {   // something machine-wide is not done on a guess
        report(args, {}, args.problem + L" Nothing was done.");
        return kNotDone;
    }
    std::vector<std::wstring> log;
    const std::wstring error = tw::runMachineCommand(args.machine, log);
    report(args, log, error);
    return error.empty() ? kDone : kFailed;
}

// Is this a start for the rescue console, and what is there to say about it?
struct ConsoleStart {
    bool wanted = false;
    const wchar_t* reason = nullptr;   // null: it was asked for
};
ConsoleStart needsConsole(const Args& args) {
    if (args.window.rescueConsole) return {true, nullptr};
    if (args.internal.recover >= tw::RecoveryRung::Console)
        return {true, L"Task Warden kept failing: this console runs instead."};
    // The windowing and security libraries are delay-loaded like every other DLL, so that a system
    // where they cannot be loaded still gets a task manager: the console needs only the kernel.
    const bool lacking = seam::attendant && seam::attendant->lacksWindowing();
    if (lacking || !tw::haveDll(L"advapi32.dll") || !tw::haveDll(L"user32.dll") || !tw::haveDll(L"gdi32.dll"))
        return {true, L"Windows' windowing libraries are missing."};
    return {};
}

// ================================================================ one copy per session
// False: another copy does what this one was started for.
bool takePlace(Instance& instance, const Args& args) {
    // Taking over from a copy that asked this one to (another build was installed under it), or that
    // has failed: once it is gone, this copy becomes the one Ctrl+Shift+Esc finds.
    if (args.internal.afterPid) {
        if (const Handle before(OpenProcess(SYNCHRONIZE, FALSE, args.internal.afterPid)); before)
            WaitForSingleObject(before.get(), kPredecessorMs);
    }
    if (args.internal.rescueChild || (seam::attendant && seam::attendant->standsAlone())) return true;
    if (!args.window.newInstance) {
        const Instance::Standing standing = instance.enter(args.window.hidden && !args.window.summon);
        if (standing == Instance::Standing::HandedOver || standing == Instance::Standing::AlreadyThere) return false;
        if (standing == Instance::Standing::OnItsOwn)
            startupMark(L"not registered: the names copies find each other by are in other hands");
        // No copy that responds was found, so there is none that looks after a rescue screen either.
        // (Another build that this copy has come up beside may do so, and then something is to be
        // seen there.)
        if (!instance.beside() || !rescue::somethingShown()) rescue::leaveOrphaned();
    }
    return true;
}

// ================================================================ the window
// What there is to tell the user when the window is up.
struct Notices {
    std::wstring text;
    bool error = false;
    void add(const std::wstring& what, bool isError) {
        if (what.empty()) return;
        text += (text.empty() ? L"" : L"  \u2022  ") + what;
        error = error || isError;
    }
};

void describeThisRun(App& app, const Args& args) {
    app.run.elevated = tw::isElevated();
    app.run.rescueChild = args.internal.rescueChild;
    app.relaunchArgs = args.relaunchArgs;
    if (app.run.rescueChild) {
        app.may.settings = App::Leave::Settings::ReadOnly;
        app.may.historyFiles = app.may.trayIcon = app.may.readouts = false;
    }
    if (seam::attendant) seam::attendant->prepare(app);
    app.summoned = args.window.summon && !app.run.offScreen;
    if (!app.run.rescueChild) return;
    // On the rescue screen, other programs' windows live on the desktop we will go back to.
    if (!args.internal.returnDesktop.empty()) tw::setWindowDesktop(args.internal.returnDesktop);
    rescue::beginChild(args.internal.rescueId, args.internal.rescueParent, args.internal.returnDesktop, [] {
        ui::Window::postMain([] {
            if (ui::Window* w = ui::Window::mainWindow()) PostMessageW(w->hwnd(), WM_CLOSE, 0, 0);
        });
    });
    app.run.watcherPid = rescue::watcherPid();
}

// Hold Ctrl+Alt+Shift while starting (or pass --reset-settings) to start from factory settings: the
// way out when a saved layout or option has made the program unusable. The keys count only when
// somebody has started the program to use it: not at sign-in, not for Ctrl+Shift+Esc.
bool resetAsked(const App& app, const Args& args) {
    if (args.window.resetSettings) return true;
    if (app.summoned || args.window.hidden) return false;
    return GetAsyncKeyState(VK_CONTROL) < 0 && GetAsyncKeyState(VK_MENU) < 0 && GetAsyncKeyState(VK_SHIFT) < 0;
}

void loadSettings(App& app, const Args& args, Notices& notices) {
    Settings& st = app.settings;
    using Use = App::Leave::Settings;
    if (app.may.settings != Use::Own) {
        if (app.may.settings == Use::ReadOnly) st.load();
        st.setReadOnly(true);
    } else if (resetAsked(app, args)) {
        const std::wstring error = st.setAside();
        if (error.empty())
            notices.add(std::wstring(L"Settings reset. The old ones are in ") + Settings::backupName(), false);
        else
            notices.add(L"Defaults for this run only. The old settings could not be put aside: " + error, true);
    } else if (st.load() == Settings::Loaded::Unreadable) {
        notices.add(L"The settings could not be read (" + st.loadProblem() + L"). Using the defaults.", true);
    }

    app.opt.load(st);
    if (!args.window.theme.empty())
        app.opt.themeMode = equalsI(args.window.theme, L"dark")    ? ui::ThemeMode::Dark
                            : equalsI(args.window.theme, L"light") ? ui::ThemeMode::Light
                                                                   : ui::ThemeMode::System;
    if (!args.window.scroll.empty()) app.opt.smoothScrollingThisRun = !equalsI(args.window.scroll, L"jump");
    if (!app.may.trayIcon) app.opt.showTrayIcon = false;
    app.opt.applyToToolkit();
}

std::wstring afterCrashText(tw::RecoveryRung rung) {
    std::wstring text = L"Restarted after a problem, with essentials only";
    if (rung >= tw::RecoveryRung::SafeGraphics) text += L" and safe graphics";
    const std::wstring note = tw::takeCrashNote();
    return note.empty() ? text : text + L"  (" + note + L")";
}

std::wstring besideText(const OtherCopy& other) {
    constexpr size_t kLongest = 200;   // (what another program calls its folder is not for us to trust)
    const std::wstring where =
        other.program.size() <= kLongest ? other.program : other.program.substr(0, kLongest) + L"\u2026";
    return L"Another copy of Task Warden is running, from " + where + L" (" + tw::buildText(other.build) + L")";
}

// The page, view, selection and filter named on the command line.
void showWhatWasAskedFor(MainWindow& win, const Args::Window& w) {
    if (!w.page.empty()) win.showPage(w.page);
    if (ProcessNavigator* pp = win.processes()) {
        pp->showMode(w.mode);
        if (!w.select.empty()) win.selectWhenListed(w.select);
        if (w.details) pp->openDetails(*w.details);
    }
    if (!w.filter.empty()) win.applyFilter(w.filter);
}

// The exit code the program was told to end with. Nothing: Windows gave an error instead of messages.
std::optional<int> messageLoop() {
    MSG msg{};
    for (;;) {
        tw::heartbeat();   // (the last message has been dealt with: this thread is not caught in a loop)
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) return (int)msg.wParam;
        if (got < 0) return std::nullopt;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// The window has gone: writes down what has to be written, and returns what the program is to end with -
// when nothing is left running that could reach the window or the application. They are then taken down by
// whoever made them. What did not finish within the grace may still be using both: in that case this does
// not come back but ends the process on the spot, with every object where it is (see App::shutdown).
int finish(App& app, MainWindow& win, Instance& instance, std::optional<int> quit) {
    // From here on this copy brings nothing to the front any more, and winding up can take a while:
    // whoever asks for a task manager now has to get a new one.
    instance.release();
    const bool nothingLeft = app.shutdown(kExitGraceMs);
    // A program whose window has stopped getting messages has failed, not ended: recovery is still
    // armed, and starts it again.
    if (!quit) std::terminate();
    const int code = seam::attendant ? seam::attendant->finished(win, *quit) : *quit;
    if (!nothingLeft) tw::endProcess(code);
    // all that matters has been written down: from here on a failure is no reason to start again
    tw::disarmCrashRecovery();
    // Taking everything down waits for the core's own threads, and one of those may be waiting for a part
    // of Windows that does not answer. It gets this long; then the process ends all the same. (The thread
    // that sees to it uses none of the objects.)
    const bool limited = tw::startDetached([code] {
        Sleep(kTakeDownMs);
        tw::endProcess(code);
    });
    if (!limited) tw::endProcess(code);
    return code;
}

// The application lives here, from before the window until after it. Nothing else holds on to it, and
// nothing uses it when the statics of the program would be destroyed: the process ends before that, by way
// of endProcess (see wWinMain).
int runWindow(const Args& args, Instance& instance) {
    // What everything that draws has in common. (First, so that it goes last: the application and the window
    // hold on to it.)
    ui::Seam& watcher = seam::attendant ? seam::attendant->drawing() : ui::Seam::none();
    const std::unique_ptr<ui::RenderContext> graphics = std::make_unique<ui::RenderContext>(watcher);
    // Safe graphics: draw everything ourselves, with no GDI fonts, bitmaps, edit controls or menus.
    if (args.window.safeGraphics || args.internal.recover >= tw::RecoveryRung::SafeGraphics)
        graphics->requestSafeGraphics(true);
    const std::unique_ptr<App> made = std::make_unique<App>(*graphics);
    App& app = *made;
    startupMark(L"core objects created");
    describeThisRun(app, args);
    Notices notices;
    if (args.internal.recover != tw::RecoveryRung::Everything) notices.add(afterCrashText(args.internal.recover), true);
    loadSettings(app, args, notices);
    if (instance.stuckCopyLeft())
        notices.add(L"Another copy, running as administrator, does not respond. Restart as administrator to end it",
                    true);
    if (const OtherCopy* other = instance.beside()) notices.add(besideText(*other), false);
    if (!args.problem.empty()) notices.add(L"Command line not understood: " + args.problem, true);
    startupMark(L"settings loaded");
    // Sampling starts now, in parallel with building the window, so data is ready when the window is.
    app.startSampling();
    startupMark(L"sampling started");

    // Who has the screen right now, before our own window takes the foreground: if we were called
    // because a program is in the way, this is most likely it.
    const HWND wasInFront = app.summoned ? GetForegroundWindow() : nullptr;
    BackgroundServices services(app);   // the process history and the kernel trace: the application's, not the window's
    {
        MainWindow win(app, services);
        if (seam::attendant) win.setAttendant(seam::attendant->attend(win));
        // "--hidden" starts in the notification area; without a tray icon that would be invisible.
        const bool hidden = args.window.hidden && app.opt.showTrayIcon && !app.summoned;
        if (win.init(!app.run.offScreen && !hidden, !args.window.noActivate)) {
            services.start();
            // The outside half of crash recovery is a process to start, which takes its time on a busy
            // machine: beside the window, not on the way to it. (Until it is there, a failure is
            // recovered from inside: see armCrashRecovery.)
            app.workers->run([] { tw::startCrashWatcher(); });
            instance.attach(win.hwnd(), msg::Summon);
            win.setInstance(instance);
            if (!app.run.offScreen && !notices.text.empty()) win.toast(notices.text, notices.error);
            showWhatWasAskedFor(win, args.window);
            // Asked for by Ctrl+Shift+Esc: be in front of whatever has the screen, by force if need be.
            if (app.summoned) win.summon(wasInFront);
            if (args.window.rescueScreen && app.run.onDesktop()) win.openRescueScreen();
            if (seam::attendant) seam::attendant->windowIsUp(win, args);
            const std::optional<int> quit = messageLoop();
            return finish(app, win, instance, quit);
        }
        instance.release();
        app.sampler.stop();
        app.files.shutdown();
    }
    // No window to be had: Windows is out of window handles or desktop memory. Last resort: the
    // rescue console, in this very process - it needs no window handle of ours, no other program
    // file and nothing but the kernel.
    size_t lent = 0;
    // (kept for this moment: see core/resilience_resources.h)
    if (void* const block = tw::takeMemoryReserve(lent)) tw::lendRescueConsole(block, lent);
    return tw::runRescueConsole(L"Windows could not create a window.", true);
}

// ================================================================ the whole of it
int run() {
    const Args args = readCommandLine();
    if (!args.refusal.empty()) return refuse(args);   // (before anything else is acted on)
    leaveStartFolder();
    if (seam::attendant) seam::attendant->begin();

    // The survival ladder. A copy restarted by crash recovery runs one rung down: without any
    // optional system component, then also without GDI objects, and finally as the rescue console.
    if (args.internal.recover >= tw::RecoveryRung::Essentials) tw::setEssentialsOnly(true);
    // Recovery restarts the program, which the rescue screen's copy must not do: there a crash simply
    // ends the process, and the copy watching the rescue screen brings the user back. Nor must an
    // installer that fails come back as a task manager.
    const bool restartOnCrash = !args.internal.rescueChild && !args.machine.asked() &&
                                (!seam::attendant || seam::attendant->restartsAfterCrash());
    tw::armCrashRecovery(args.internal.recover, args.relaunchArgs, restartOnCrash);

    if (const ConsoleStart console = needsConsole(args); console.wanted)
        return tw::runRescueConsole(console.reason, true);
    // Asking for the windowing library is what connects a new process to Windows' window system: a question
    // to the session's subsystem process, which in turn asks services. With every processor taken by more
    // urgent work those do not get their turn, and the answer can take many seconds, for any program and
    // however urgent this thread is. The timeline says when that is behind us.
    startupMark(L"window system reached");
    // (needs to know whether this copy has administrator rights: the security library is there now)
    tw::hardenForRights();
    if (args.machine.asked()) {
        stepBack();   // nobody is waiting for this at the cost of everything else
        return changeMachine(args);
    }

    tw::claimResources();
    tw::acquireDebugPrivilege();   // (administrators only: to see and to end the processes of other users)
    tw::setThreadRole(tw::ThreadRole::Interactive);
    if (seam::attendant) seam::attendant->beforeWindow();
    static Instance instance;   // (as long as the process: the window keeps a pointer to it)
    if (!takePlace(instance, args)) return kDone;
    return runWindow(args, instance);
}

}   // namespace
}   // namespace app

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    app::stepToFront();
    tw::hardenProcess();   // before anything is loaded or read: see core/hardening.h
    // The watcher of another copy (see core/resilience.h): it waits, and loads nothing.
    if (__argc == 3 && __wargv && wcscmp(__wargv[1], L"--watch") == 0) return tw::runCrashWatcher(__wargv[2]);
    tw::startupMark(L"program entry (Windows loader finished)");
    // However it ends, it is an orderly end: nothing is restarted, and nothing is unwound that a
    // thread still running might use.
    tw::endProcess(app::run());
}
