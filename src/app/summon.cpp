#include "app/summon.h"

#include "app/application.h"
#include "app/instance.h"
#include "app/mainwindow.h"
#include "app/rescue_screen.h"
#include "core/gpukmt.h"
#include "core/process_windows.h"

namespace app {

using namespace tw;

namespace {

// Seconds.
struct SummonTiming {
    static constexpr double kAgain = 8.0;   // asked for a second time within this: the first time did not help
    // the window manager needs about this long to put a new order on the screen
    static constexpr double kFirstCheck = 0.6;
    static constexpr double kRetry = 0.5;   // between attempts to take the foreground
    // losing the foreground sooner than this is not the user going elsewhere
    static constexpr double kSettle = 1.0;
    static constexpr double kOwnAlt = 1.0;   // how long an ALT press of ours may take to reach our own window
};
constexpr int kForegroundRetries = 2;

constexpr UINT kKeepPlace = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;

}   // namespace

// Notes the window that is in the way: whose it really is (a hung window is shown as a "ghost" that
// belongs to the window manager), whether it had stopped responding, and whether it filled the
// screen we are on.
void Summoner::noteCulprit(HWND seen) {
    const HWND real = resolveGhostWindow(seen);
    culprit_.window = ForeignWindow::note(real);
    culprit_.hung = isHung(seen) || isHung(real);
    // (the desktop fills the screen and is in nobody's way)
    culprit_.covers = !isShellFurniture(seen) && fillsItsScreen(seen);
    // (For a hung window the wider test: a maximized window that no longer responds and covers the
    // whole monitor is as much in the way as a full-screen one.)
    if (culprit_.hung && (reachesOverItsMonitor(seen) || reachesOverItsMonitor(real)) &&
        MonitorFromWindow(seen, MONITOR_DEFAULTTONEAREST) == MonitorFromWindow(win_.hwnd(), MONITOR_DEFAULTTONEAREST))
        hungFullScreen_ = true;
    // Whose process it is - but never a part of Windows itself (a ghost we could not resolve
    // belongs to the window manager, the desktop to Explorer): those are not offered for ending.
    culprit_.pid = isShellFurniture(seen) ? 0 : processOfWindow(seen);
    if (const ProcRow* row = culprit_.pid && app_.snap ? app_.snap->find(culprit_.pid) : nullptr)
        if (row->flags & PF_Critical) culprit_.pid = 0;
}

void Summoner::comeForward() {
    const ForegroundResult r = forceForeground(win_.hwnd(), *app_.workers);
    if (r.pressedAlt) ignoreAltUntil_ = monotonicSeconds() + SummonTiming::kOwnAlt;
}

// In front of topmost windows, too. A window that turns topmost is not always put in front of the ones
// that are topmost already (Windows has been seen to put it behind them, on the same machine, an hour
// after it put it in front): so the place at the very top is asked for as well, which Windows grants
// the program that has the foreground. Called again once we have it.
void Summoner::stepAbove() {
    if (!SetWindowPos(win_.hwnd(), HWND_TOPMOST, 0, 0, 0, 0, kKeepPlace)) return;
    SetWindowPos(win_.hwnd(), HWND_TOP, 0, 0, 0, 0, kKeepPlace);
    if (!app_.opt.alwaysOnTop) topmost_ = true;
}

void Summoner::stepDown() {
    if (!topmost_) return;
    // (Refused: tried again at the next tick.)
    if (!app_.opt.alwaysOnTop && !SetWindowPos(win_.hwnd(), HWND_NOTOPMOST, 0, 0, 0, 0, kKeepPlace)) return;
    topmost_ = false;
    culprit_ = {};
}

void Summoner::summon(HWND wasInFront) {
    stayInFront();   // before anything that could be kept waiting (see core/resilience_resources.h)
    if (instance_) instance_->acknowledge();   // tells the copy that asked: alive, and coming
    if (rescue::isOpen()) return;              // the user is on the rescue screen, looking at the other copy
    const HWND me = win_.hwnd();
    const double now = monotonicSeconds();
    // Asked for again within seconds, with nothing from the user having reached this window in
    // between: whatever we did the first time, they still cannot see or use us.
    const bool again =
        summonedAt_ > 0 && now - summonedAt_ < SummonTiming::kAgain && !userActed_ && !app_.run.rescueChild;
    if (!again) {
        culprit_ = {};
        hungFullScreen_ = false;
        calledFor_ = 0;
    }
    const HWND front = wasInFront && IsWindow(wasInFront) ? wasInFront : GetForegroundWindow();
    if (front && front != me && ForeignWindow::note(front).pid != GetCurrentProcessId()) noteCulprit(front);
    summonedAt_ = now;
    userActed_ = false;
    if (again && (culprit_.hung || culprit_.covers || hungFullScreen_ || exclusiveFullscreenOwned() ||
                  GetForegroundWindow() != me)) {
        win_.openRescueScreen();
        return;
    }

    win_.showNow();
    // What lies over us is in the way as much as what had the keyboard: a window that has stopped
    // responding and covers the screen need not be the one in front. A window that had stopped responding
    // stays the one to deal with: something else that lies over us as well (a panel of the shell, a
    // dialog) is in the way, but not what we were called for.
    const auto noteCover = [&] {
        const HWND cover = windowCovering(me);
        if (!cover) return false;
        if (!culprit_.hung || isHung(cover)) noteCulprit(cover);
        culprit_.covers = true;
        return true;
    };
    noteCover();
    // Above a program that fills the screen or has stopped responding, topmost windows included -
    // for as long as it is there (see onTick). Before we come forward: nobody should see us in front
    // and still underneath.
    if ((culprit_.hung || culprit_.covers) && !app_.opt.alwaysOnTop) stepAbove();
    comeForward();
    // Having the focus is not enough if something still lies on top of us.
    if (noteCover()) stepAbove();
    if (culprit_.window && culprit_.hung) pushAside(culprit_.window, *app_.workers);
    // Whoever is in the way is most likely what the user wants to deal with: show the process list
    // with that program selected, so that Delete ends it. Also when it still answers Windows: a game
    // that is stuck usually goes on taking its messages. (An ordinary window, maximized or not, is
    // not in the way: we are in front of it.)
    if (culprit_.pid && (culprit_.hung || culprit_.covers)) {
        calledFor_ = selectPid_ = culprit_.pid;
        win_.showProcesses();
        if (app_.snap) onSample(*app_.snap);   // (not in the list yet: selected as soon as it shows up in a sample)
    }
    checkAt_ = now + SummonTiming::kFirstCheck;
    retries_ = 0;
    win_.invalidate();
}

void Summoner::onSample(const Snapshot& snap) {
    if (!selectPid_ || !snap.find(selectPid_)) return;
    const u32 pid = selectPid_;
    selectPid_ = 0;
    win_.goToProcess(pid);
}

// Did it work?
void Summoner::check(double now) {
    checkAt_ = 0;
    const HWND me = win_.hwnd();
    const bool inFront = GetForegroundWindow() == me;
    // Not in front although it came forward: once more. Not when the user has used this window since it was
    // called: then it was seen, and what is in front now is where they went.
    if (!inFront && !userActed_ && retries_ < kForegroundRetries) {
        ++retries_;
        comeForward();
        checkAt_ = now + SummonTiming::kRetry;
        return;
    }
    // In front as far as Windows is concerned. Is the screen really showing us?
    const OnScreen shown = win_.onScreenProbe();
    const HWND cover = windowCovering(me);
    const bool exclusive = exclusiveFullscreenOwned();
    // A program that had stopped responding filled this screen, and the screen shows something other
    // than us, or cannot be read: the program still owns the display, as a hung full-screen game
    // does. Nothing we draw there can be seen. Go where it cannot follow. (When there was nothing to
    // compare - short of memory, say - that proves nothing: then what Windows knows about the
    // display and its windows decides, here and below.)
    const bool unseen =
        shown == OnScreen::No || shown == OnScreen::Unreadable || (shown == OnScreen::Unknown && exclusive);
    if (hungFullScreen_ && unseen)
        win_.openRescueScreen();
    else if (shown == OnScreen::No && exclusive)
        win_.openRescueScreen();
    else if (!inFront && culprit_.hung)
        win_.openRescueScreen();
    // Still covered although we are topmost: the window above us is in a band of the window
    // manager we cannot enter. If it is hung, only the rescue screen gets past it.
    else if (cover && isHung(cover)) {
        // It is what the user will want to end there, whatever had the keyboard when we were called.
        if (!culprit_.hung) noteCulprit(cover);
        if (culprit_.pid) calledFor_ = culprit_.pid;
        win_.openRescueScreen();
    }
}

void Summoner::onTick(double now) {
    if (checkAt_ > 0 && now >= checkAt_) check(now);
    // Step back down from topmost once the program that made it necessary is gone or out of the way.
    const HWND w = culprit_.window.window;
    if (topmost_ && (!culprit_.window.still() || !IsWindowVisible(w) || IsIconic(w))) stepDown();
}

// We went topmost to get in front of a full-screen program. When the user goes back to it (and it
// is responding), step down again so that we do not sit on top of it.
void Summoner::onDeactivated(double now) {
    if (topmost_ && !culprit_.hung && now - summonedAt_ > SummonTiming::kSettle) stepDown();
}

// (Failing the one we were called for, whatever was in front: asked for twice, the user wants to get at it.)
u32 Summoner::handOver() {
    checkAt_ = 0;
    return calledFor_ ? calledFor_ : culprit_.pid;
}

}   // namespace app
