#include "hooks/test_only.h"

#include "hooks/app_window.h"

#include "app/readout.h"
#include "app/seams.h"
#include "core/buildinfo.h"

namespace app::hooks {

using namespace tw;

// ================================================================ the window
int WindowAccess::timesBuilt(int page) const {
    return page >= 0 && page < win_.pageCount() ? win_.slots_[(size_t)page].built : 0;
}

std::wstring WindowAccess::describeOptions() const {
    const Options& o = win_.app().opt;
    const ProcessHistory::Config history = win_.app().procHistory.config();
    const InstallView now = InstallView::read();   // (a test run may wait for the disk)
    const int boot = win_.bootCapture_ ? (*win_.bootCapture_ ? 1 : 0) : -1;
    // newer: whether a file has taken the place of this copy's, and the number that one has (0: none, or not known).
    const u32 waiting = win_.waitingBuild() ? win_.waitingBuild()->number : 0;
    std::wstring line = format(L"options: build=%u visible=%d", buildNumber(), IsWindowVisible(win_.hwnd()) ? 1 : 0);
    line +=
        format(L" closeToTray=%d smooth=%d compact=%d tray=%d trayAdded=%d", o.closeToTray ? 1 : 0,
               o.smoothScrolling ? 1 : 0, o.compactRows ? 1 : 0, o.showTrayIcon ? 1 : 0, win_.tray_.added() ? 1 : 0);
    line += format(L" zoom=%d scale=%.3f", o.zoomPercent, win_.scale());
    line += format(L" autostart=%d taskmgr=%d taskmgrBroken=%d installedCopy=%d newer=%d:%u", now.autoStart ? 1 : 0,
                   now.opensTaskWarden() ? 1 : 0, now.opensNothing() ? 1 : 0, now.runningInstalled ? 1 : 0,
                   win_.buildWaiting() ? 1 : 0, waiting);
    line += format(L" historyOnDisk=%d historyDays=%d historyWrites=%d bootCapture=%d", o.historyOnDisk ? 1 : 0,
                   o.historyDays, history.keepOnDisk ? 1 : 0, boot);
    return line;
}

// ================================================================ the readouts
std::wstring WindowAccess::describeReadouts() const {
    if (!win_.readouts_) return L"readout: none";
    const Readouts& r = *win_.readouts_;
    const RECT b = r.bar_.rect(), o = r.overlay_.rect();
    std::wstring line = format(L"readout: shown=%d why=\"%s\" rect=%ld,%ld,%ld,%ld", r.bar_.visible() ? 1 : 0,
                               r.barWhyHidden_.c_str(), b.left, b.top, b.right, b.bottom);
    line += format(L" columns=%d room=%ld buttonsKnown=%d buttonsEnd=%ld items=%s", r.barColumns_, r.barFree_,
                   r.buttons_->known.load() ? 1 : 0, r.buttons_->end.load(), gaugesToText(r.opt.taskbarItems).c_str());
    // What each of them says: "space=C: 87%; link=ok (3 marks, 0 lost)".
    std::wstring shows;
    for (const auto& [gauge, reading] : r.cells(r.opt.taskbarItems)) {
        shows += (shows.empty() ? L"" : L"; ") + std::wstring(gaugeDef(gauge).key) + L"=" +
                 (reading.label.empty() ? L"" : reading.label + L" ") + reading.text;
        if (gauge != Gauge::Link) continue;
        const auto lost =
            std::count_if(reading.marks.begin(), reading.marks.end(), [](const LinkMark& m) { return !m.answered; });
        shows += format(L" (%zu marks, %zu lost)", reading.marks.size(), static_cast<size_t>(lost));
    }
    line += L" shows=\"" + shows + L"\"";
    line += format(L" | overlay: on=%d shown=%d why=\"%s\" rect=%ld,%ld,%ld,%ld", r.opt.overlay ? 1 : 0,
                   r.overlay_.visible() ? 1 : 0, r.overlayWhyHidden_.c_str(), o.left, o.top, o.right, o.bottom);
    line += format(L" hotkey=%s registered=%d items=%s", r.opt.overlayHotkey.c_str(), r.hotkey_.empty() ? 0 : 1,
                   gaugesToText(r.opt.overlayItems).c_str());
    return line;
}

std::wstring WindowAccess::walkTrayMenu() {
    using Choice = MainWindow::TrayChoice;
    const auto menu = win_.makeTrayMenu(false);
    const int items = menu ? GetMenuItemCount(menu.get()) : -1;
    for (const Choice choice : {Choice::OnTop, Choice::OnTop, Choice::Pause, Choice::Pause})
        win_.onTrayChoice(choice, false);
    return format(L"traymenu: items=%d onTop=%d paused=%d", items, win_.app().opt.alwaysOnTop ? 1 : 0,
                  win_.app().opt.refreshMs <= 0 ? 1 : 0);
}

void WindowAccess::openReadoutMenu() {
    if (!win_.readouts_) return;
    const RECT r = win_.readouts_->bar_.rect();
    win_.readouts_->showReadoutMenu(POINT{r.right, r.top});
}

void WindowAccess::pressOverlayHotkey() {
    if (win_.readouts_) win_.readouts_->onHotkey(Readouts::kHotkeyId);
}

void WindowAccess::setReadoutRoom(LONG pixels) {
    if (!win_.readouts_) return;
    Readouts& r = *win_.readouts_;
    if (pixels < 0)
        r.roomFor = nullptr;
    else
        r.roomFor = [pixels](std::optional<LONG>) {
            return std::optional<LONG>(pixels);
        };
    r.placeTaskbar();
}

const ui::Canvas* WindowAccess::readoutPicture() const {
    return win_.readouts_ ? &win_.readouts_->bar_.canvas() : nullptr;
}
const ui::Canvas* WindowAccess::overlayPicture() const {
    return win_.readouts_ ? &win_.readouts_->overlay_.canvas() : nullptr;
}

}   // namespace app::hooks
