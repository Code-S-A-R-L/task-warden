// What makes taskwarden-test.exe of taskwarden.exe: takes part in a run of the program, from its command
// line to its exit code (app/seams.h), and does what the test switches ask for.
//
// It cannot be taken for the program it tests, nor do its work: its window and its file say what it is, it
// changes nothing on this computer outside a sandbox, it does not stand in for Task Manager, and it never
// finds, or is found by, a copy that somebody works with.
#include "hooks/test_only.h"

#include "app/application.h"
#include "app/mainwindow.h"
#include "app/seams.h"
#include "hooks/app_args.h"
#include "hooks/app_drawing.h"
#include "hooks/app_failures.h"
#include "hooks/app_instance.h"
#include "hooks/app_report.h"
#include "hooks/app_script.h"
#include "hooks/core_faults.h"
#include "hooks/core_sandbox.h"

namespace app::hooks {

using namespace tw;

namespace {

// The exit code when the report of a run could not be written. (The others: ScriptDriver, app/main.cpp.)
constexpr int kReportNotWritten = 4;

bool isName(const std::wstring& text) {   // (see setInstanceName)
    return std::any_of(text.begin(), text.end(), [](wchar_t ch) { return iswalnum(ch) != 0; });
}

// The name by which this copy and others find each other: the one it was given, or else that of its
// sandbox. A copy that has neither still has one, so that it is kept apart from what the user runs.
std::wstring instanceNameFor(const TestArgs& t) {
    if (isName(t.instanceName)) return t.instanceName;
    if (t.sandbox.empty()) return L"test";
    // Made from the whole path: two sandboxes whose folders have the same name are two sandboxes.
    std::wstring path = toLower(t.sandbox);
    while (!path.empty() && path.back() == L'\\')
        path.pop_back();
    u64 hash = 1469598103934665603ull;
    for (wchar_t ch : path)
        hash = (hash ^ ch) * 1099511628211ull;
    return format(L"sandbox%016llx", hash);
}

class TestRun final : public Attendant {
public:
    // ---- the command line
    MoreSwitches& switches() override { return switches_; }

    std::wstring refusal(const Args& args) override {
        if (args.standsIn)
            return L"This is a program for tests: it does not stand in for Task Manager. Nothing was done.";
        if (args.machine.asked() && asked().sandbox.empty())
            return L"This is a program for tests: it installs itself, and changes what is registered with Windows, "
                   L"in a sandbox and nowhere else. Nothing was done.";
        return {};
    }

    // For people and scripts to read: a line for each thing done; a failure is the last, as "error: ...".
    void report(const std::vector<std::wstring>& log, const std::wstring& error) override {
        if (asked().installLog.empty()) return;
        std::wstring text;
        for (const std::wstring& line : log)
            text += line + L"\r\n";
        if (!error.empty()) text += L"error: " + error + L"\r\n";
        const std::string utf8 = narrow(text);
        DWORD written = 0;
        const wchar_t* const path = asked().installLog.c_str();
        const Handle f(CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (f) WriteFile(f.get(), utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    }

    // ---- before there is a window
    // Everything that has to be in force before anything else happens: which copies this one finds, which
    // computer it works on, which DLLs are not there, how much of the machine may be used.
    void begin() override {
        const TestArgs& t = asked();
        setInstanceName(instanceNameFor(t));
        if (t.sandbox.empty()) {
            tw::hooks::changeNothing();
        } else {
            tw::hooks::enterSandbox(t.sandbox);
            tw::hooks::setAppDataRoot(t.sandbox + L"\\AppData");
        }
        constexpr std::wstring_view kDll = L"dll:";
        for (const std::wstring& what : t.fail)
            if (startsWithI(what, kDll)) tw::hooks::blockDll(what.substr(kDll.size()));
        if (t.budget >= 0) tw::hooks::forceBudget(t.budget);
        drawing_.apply(t);
    }

    bool restartsAfterCrash() const override { return !asked().noRecover && !offScreen(); }
    bool lacksWindowing() const override { return asked().fails(L"core"); }
    void beforeWindow() override { exhaustHandles(asked().exhaust, true); }
    bool standsAlone() const override { return offScreen(); }
    ui::Seam& drawing() override { return drawing_; }

    void prepare(App& app) override {
        const TestArgs& t = asked();
        app.titleMark = L" [test]";
        app.run.offScreen = offScreen();
        app.rescueArguments = rescueArguments();
        // Of the files that are kept, a test copy has only those in its sandbox: the others belong to whoever
        // works with the program. And it shows nothing beside its window unless it is told to.
        App::Leave& may = app.may;
        using Use = App::Leave::Settings;
        if (offScreen())
            may.settings = Use::None;
        else if (t.sandbox.empty())
            may.settings = Use::ReadOnly;
        may.historyFiles = may.historyFiles && !offScreen() && !t.sandbox.empty();
        may.trayIcon = may.trayIcon && !offScreen();
        may.readouts = may.readouts && !offScreen() && t.readout;
    }

    // ---- the window
    std::unique_ptr<WindowAttendant> attend(MainWindow& window) override {
        auto driver = std::make_unique<ScriptDriver>(window, drawing_);
        driver_ = driver.get();
        return driver;
    }

    void windowIsUp(MainWindow& window, const Args& args) override {
        const TestArgs& t = asked();
        if (offScreen()) sizeOffScreen(window);
        if (args.internal.rescueChild && t.rescueMs > 0) driver_->reportRescueAfter(t.rescueMs, t.rescueLog);
        if (t.hangMs > 0) driver_->hangAfter(t.hangMs);
        if (const std::optional<CrashOrder> crash = crashFromText(t.crash)) {
            if (crash->onOwnThread)
                crashInBackground(crash->afterMs);
            else
                driver_->crashAfter(crash->afterMs, crash->how);
        }
        // A copy that takes over from another one goes on in its log.
        if (!t.script.empty()) driver_->run(t.script, t.log, args.internal.afterPid != 0);
        constexpr int kSamples = 3;   // enough for rates and for a graph with something in it
        if (offScreen()) driver_->scheduleScreenshot(t.screenshot, t.delayMs, kSamples);
        exhaustHandles(t.exhaust, false);   // (last: everything above is set up)
    }

    int finished(MainWindow& window, int code) override {
        const std::wstring& file = asked().timing;
        const bool written = file.empty() || writeTimingReport(file, window, drawing_, driver_->clipFaults());
        return written || code ? code : kReportNotWritten;
    }

private:
    const TestArgs& asked() const { return switches_.args(); }
    bool offScreen() const { return !asked().screenshot.empty(); }

    // What the copy on the rescue screen has to know of this run.
    std::wstring rescueArguments() const {
        const TestArgs& t = asked();
        std::wstring all = L"--instance-name " + quoteArg(instanceNameFor(t));
        if (t.rescueMs > 0) all += format(L" --rescue-test %d", t.rescueMs);
        if (!t.rescueLog.empty()) all += L" --rescue-log " + quoteArg(t.rescueLog);
        if (!t.rescueChildArgs.empty()) all += L" " + t.rescueChildArgs;
        return all;
    }

    // A window that is never shown, at the size the run asks for.
    void sizeOffScreen(MainWindow& window) const {
        constexpr int kWidth = 1240, kHeight = 800;
        constexpr float kLargest = 32000;
        const TestArgs& t = asked();
        const auto pixels = [&](int dips) {
            return (LONG)std::min(kLargest, (float)dips * window.scale());
        };
        RECT rc{0, 0, pixels(t.width ? t.width : kWidth), pixels(t.height ? t.height : kHeight)};
        AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(window.hwnd()));
        SetWindowPos(window.hwnd(), nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    TestSwitches switches_{isElevated()};
    TestDrawing drawing_;
    ScriptDriver* driver_ = nullptr;   // the window's; there from attend() until the window goes
};

// Here before the program's first instruction of its own, and never destroyed.
const bool g_attends = [] {
    seam::attendant = new TestRun;
    return true;
}();

}   // namespace

}   // namespace app::hooks
