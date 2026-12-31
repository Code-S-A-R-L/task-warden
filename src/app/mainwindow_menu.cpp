// The main window's menus: Settings, and the one of the icon in the notification area; and the About box.
#include "app/mainwindow.h"
#include "app/mainwindow_frame.h"
#include "app/readout.h"
#include "core/bootcapture.h"
#include "core/buildinfo.h"
#include "core/owned.h"

namespace app {

using namespace tw;
using ui::Menu;
using ui::MenuItem;
using ui::Point;
using ui::ThemeMode;

// ================================================================ Settings
// (What stands in named(...) is what a program calls an item: it stays when the wording changes.)

// An item that switches one option on and off.
MenuItem& MainWindow::addToggle(MenuItem& to, const wchar_t* id, std::wstring text, bool Options::* option) {
    return to
        .add(std::move(text),
             [this, option] {
                 app_.opt.*option = !(app_.opt.*option);
                 optionsChanged();
             })
        .named(id)
        .check(app_.opt.*option);
}

void MainWindow::addDisplayItems(Menu& m) {
    const Options& o = app_.opt;
    MenuItem& theme = m.add(L"Theme");
    struct Choice {
        const wchar_t *text, *id;
        ThemeMode mode;
    };
    static const Choice kThemes[] = {{L"Use system setting", L"theme.system", ThemeMode::System},
                                     {L"Dark", L"theme.dark", ThemeMode::Dark},
                                     {L"Light", L"theme.light", ThemeMode::Light}};
    for (const Choice& choice : kThemes)
        theme
            .add(choice.text,
                 [this, mode = choice.mode] {
                     app_.opt.themeMode = mode;
                     setThemeMode(mode);
                     optionsChanged();
                 })
            .named(choice.id)
            .radioCheck(o.themeMode == choice.mode);
    MenuItem& zoom = m.add(L"Zoom");
    for (int percent : kZoomSteps)
        zoom.add(percent == setting::zoom.def ? format(L"%d%%\tCtrl+0", percent) : format(L"%d%%", percent),
                 [this, percent] { setZoomPercent(percent); })
            .named(format(L"zoom.%d", percent))
            .radioCheck(o.zoomPercent == percent);
    MenuItem& speed = m.add(L"Update speed");
    for (int ms : kUpdateSpeeds)
        speed.add(L"Every " + intervalLabel(ms), [this, ms] { setRefreshInterval(ms); })
            .named(format(L"speed.%d", ms))
            .radioCheck(o.refreshMs == ms);
    speed.add(L"Paused", [this] { setRefreshInterval(0); }).named(L"speed.paused").radioCheck(o.refreshMs == 0);
    MenuItem& highlight = m.add(L"Highlight new and exited processes");
    for (int seconds : {0, 2, 4, 10})
        highlight
            .add(seconds == 0 ? std::wstring(L"Off") : format(L"For %d seconds", seconds),
                 [this, seconds] {
                     app_.opt.highlightSecs = seconds;
                     optionsChanged();
                 })
            .named(format(L"highlight.%d", seconds))
            .radioCheck(o.highlightSecs == seconds);
    m.sep();
    m.add(L"Always on top", [this] { setAlwaysOnTop(!app_.opt.alwaysOnTop); })
        .named(L"window.top")
        .check(o.alwaysOnTop);
    addToggle(m.root, L"view.compact", L"Compact rows", &Options::compactRows);
    m.add(L"Smooth scrolling",
          [this] {
              app_.opt.smoothScrolling = !app_.opt.smoothScrolling;
              app_.opt.smoothScrollingThisRun.reset();   // chosen now: what the command line said is over
              optionsChanged();
          })
        .named(L"view.smooth")
        .check(o.smoothScrolling);
    addToggle(m.root, L"view.pseudo", L"Show Idle and Interrupts rows", &Options::showPseudoProcesses);
    addToggle(m.root, L"view.signatures", L"Verify image signatures", &Options::verifySignatures);
    m.add(L"Resolve network addresses to host names", [this] { setResolveAddresses(!app_.opt.resolveAddresses); })
        .named(L"network.names")
        .check(o.resolveAddresses);
    addToggle(m.root, L"process.confirm", L"Confirm before ending several processes", &Options::confirmEndTask);
    m.sep();
    addToggle(m.root, L"tray.icon", L"Show notification area icon", &Options::showTrayIcon);
    addToggle(m.root, L"tray.minimize", L"Minimize to notification area", &Options::minimizeToTray)
        .enable(o.showTrayIcon);
    addToggle(m.root, L"tray.close", L"Close to notification area", &Options::closeToTray).enable(o.showTrayIcon);
}

void MainWindow::addHistoryItems(MenuItem& parent) {
    const Options& o = app_.opt;
    parent
        .add(L"Keep on disk between runs",
             [this] {
                 app_.opt.historyOnDisk = !app_.opt.historyOnDisk;
                 optionsChanged();
                 if (!app_.opt.historyOnDisk)
                     toast(L"History is kept in memory only from now on. Clear removes the files already written.");
             })
        .named(L"history.disk")
        .check(o.historyOnDisk);
    MenuItem& keep = parent.add(L"Keep for");
    for (int days : {1, 7, 30, 90})
        keep.add(days == 1 ? std::wstring(L"1 day") : format(L"%d days", days),
                 [this, days] {
                     app_.opt.historyDays = days;
                     optionsChanged();
                 })
            .named(format(L"history.days.%d", days))
            .radioCheck(o.historyDays == days);
    // (Not on offer until it is known whether it is on: which question to ask depends on it.)
    parent.add(L"Capture from boot\u2026", [this] { toggleBootCapture(); })
        .named(L"history.boot")
        .check(bootCapture_.value_or(false))
        .enable(bootCapture_.has_value() && !setupStepRunning_);
    parent.add(L"Open the History page", [this] { goToPage(named_.history); })
        .named(L"history.open")
        .enable(named_.history != nullptr);
}

// What is registered with Windows, and installing. All of it was looked up in the background; what
// is not known yet, and what is being changed at this moment, is not on offer.
void MainWindow::addSetupItems(Menu& m) {
    const InstallView* view = installWatch_.view();
    const InstallView now = view ? *view : InstallView{};
    const bool ready = view && !setupStepRunning_;
    // the administrator question would appear on the desktop the user cannot see
    const bool onRescue = app_.run.rescueChild;
    m.add(L"Start when I sign in", [this, on = !now.autoStart] { setStartAtSignIn(on); })
        .named(L"signin.start")
        .check(now.autoStart)
        .enable(ready);
    m.sep();
    // Ctrl+Shift+Esc and the installed copy. Turning the replacement on installs this build first:
    // what Windows starts in place of Task Manager must have a fixed home, not wherever a copy was
    // run from. Windows asks for administrator rights when they are needed.
    m.add(now.opensNothing() ? L"Use Task Warden instead of Task Manager  (broken: choose to repair)"
                             : L"Use Task Warden instead of Task Manager",
          [this, on = !now.opensTaskWarden()] { setTaskManagerReplacement(on); })
        .named(L"taskmgr.replace")
        .check(now.opensTaskWarden())
        .enable(ready && !onRescue);
    if (buildWaiting()) {
        const std::wstring which = waitingBuild() ? buildText(*waitingBuild()) : L"the build that was installed";
        m.add(L"Restart to use " + which, [this] { restartIntoNewBuild(); }).named(L"build.restart").enable(!onRescue);
    } else if (!view) {
        m.add(L"Looking for an installed copy\u2026").enable(false);
    } else if (!now.runningInstalled) {
        const std::wstring mine = L"  (" + buildText() + L")";
        std::wstring text = L"Install on this computer" + mine;
        bool same = false;
        if (now.copy.present) {
            // (It is an update only where the installed copy is known to be the older one.)
            const auto relation = now.copy.readable ? compareBuilds(now.copy.id, thisBuild()) : BuildRelation::Another;
            const std::wstring theirs = now.copy.readable ? L"  (" + buildText(now.copy.id) + L")" : std::wstring();
            same = relation == BuildRelation::Same;
            text = relation == BuildRelation::Older ? L"Update the installed copy" + theirs + L" to this one" + mine
                                                    : L"Replace the installed copy" + theirs + L" by this one" + mine;
        }
        if (!same) m.add(text, [this] { installThisCopy(); }).named(L"build.install").enable(ready && !onRescue);
    }
    if (!app_.run.elevated)
        m.add(L"Restart as administrator", [this] { restartElevated(); })
            .named(L"admin.restart")
            .enable(!setupStepRunning_ && !onRescue);
}

void MainWindow::showSettingsMenu(Point at) {
    const bool onRescue = app_.run.rescueChild;
    Menu m;
    addDisplayItems(m);
    addHistoryItems(m.add(L"Process history"));
    if (readouts_ && !onRescue) {
        readouts_->addTaskbarMenu(m.add(L"Taskbar readout"));
        readouts_->addOverlayMenu(m.add(L"Overlay on full-screen programs"));
    }
    addSetupItems(m);
    if (onRescue)
        m.add(L"Return to my desktop\tEsc", [this] { exitApp(); }).named(L"rescue.leave");
    else
        m.add(L"Rescue screen", [this] { openRescueScreen(); }).named(L"rescue.open");
    m.add(L"About Task Warden  (" + buildText() + L")", [this] { showAbout(); }).named(L"about");
    if (!onRescue) m.add(L"Exit Task Warden", [this] { exitApp(); }).named(L"exit");
    installWatch_.look();   // (so that the next time the menu opens it is up to date, whoever has changed something)
    if (!bootCapture_) lookUpBootCapture();   // (it could not be told before: once more)
    m.popup(*this, at);
}

// ================================================================ the notification area icon's menu
// `shown`: the window can be seen, so the first choice hides it. Null: Windows has no menu to give.
Owned<HMENU, DestroyMenu> MainWindow::makeTrayMenu(bool shown) const {
    Owned<HMENU, DestroyMenu> menu(CreatePopupMenu());
    const HMENU h = menu.get();
    const auto item = [h](TrayChoice choice, const wchar_t* text, bool ticked = false) {
        return AppendMenuW(h, MF_STRING | (ticked ? MF_CHECKED : 0), (UINT)choice, text) != 0;
    };
    const bool built = h && item(TrayChoice::ShowOrHide, shown ? L"Hide" : L"Open Task Warden") &&
                       item(TrayChoice::OnTop, L"Always on top", app_.opt.alwaysOnTop) &&
                       item(TrayChoice::Pause, L"Pause updates", app_.opt.refreshMs <= 0) &&
                       AppendMenuW(h, MF_SEPARATOR, 0, nullptr) && item(TrayChoice::Exit, L"Exit Task Warden");
    if (!built) return {};
    SetMenuDefaultItem(h, (UINT)TrayChoice::ShowOrHide, FALSE);
    return menu;
}

void MainWindow::onTrayChoice(TrayChoice chosen, bool shown) {
    switch (chosen) {
        case TrayChoice::ShowOrHide:
            if (shown)
                ShowWindow(hwnd(), SW_HIDE);
            else
                openFromOutside();
            break;
        case TrayChoice::OnTop: setAlwaysOnTop(!app_.opt.alwaysOnTop); break;
        case TrayChoice::Pause: togglePause(); break;
        case TrayChoice::Exit: exitApp(); break;
        case TrayChoice::Nothing: break;
    }
}

void MainWindow::showTrayMenu(POINT at) {
    const bool shown = IsWindowVisible(hwnd()) && !IsIconic(hwnd());
    const Owned<HMENU, DestroyMenu> menu = makeTrayMenu(shown);
    if (!menu) {   // the window has the same choices
        openFromOutside();
        return;
    }
    // (or the menu would stay open when the user clicks elsewhere; the empty message below belongs
    // to it)
    SetForegroundWindow(hwnd());
    const UINT chosen = (UINT)TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, at.x,
                                               at.y, hwnd(), nullptr);
    PostMessageW(hwnd(), WM_NULL, 0, 0);
    onTrayChoice((TrayChoice)chosen, shown);
}

// ================================================================ About
void MainWindow::showAbout() {
    // Which copy is this, and is it the one Ctrl+Shift+Esc starts? The questions a build number is for.
    const std::wstring which = describeThisCopy(installWatch_.view(), buildWaiting(), waitingBuild());
    ui::showMessage(*this, std::wstring(product::kName) + L" " + versionText(),
                    std::wstring(product::kDescription) + L"\n\n" + which +
                        L"\n\nKeyboard: Ctrl+F filter  \u2022  Ctrl+1\u20269 switch view  \u2022  Del end task  \u2022 "
                        L" Shift+Del end tree  \u2022  "
                        L"F5 refresh  \u2022  Pause freeze  \u2022  Ctrl+N run task  \u2022  F10 settings  \u2022  Tab "
                        L"next control  \u2022  Ctrl+Plus and Ctrl+Minus zoom\n"
                        L"Command line: tw.exe (ps, tree, top, kill, info, sys, ports, services \u2026)\n\n" +
                        // The legal notices. The attribution line is the one the licence's additional
                        // term (GPL section 7(b)) requires every modified version to keep here.
                        product::kCopyright + L"\n" + product::kLicence + L" It comes with no warranty.\n" +
                        product::kAttribution +
                        L"\nThe built-in fallback font is drawn from Cascadia Mono, \u00A9 Microsoft Corporation, SIL "
                        L"Open Font License 1.1.");
}

}   // namespace app
