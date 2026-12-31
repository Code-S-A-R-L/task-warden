// The rescue screen: a private desktop that shows Task Warden and nothing else. Switching to it is
// what Ctrl+Alt+Del does for Windows: a program that owns the display, or covers it and no longer
// responds, cannot follow. From there it can be ended, and the user is taken back.
// (Not to be confused with the rescue console, core/rescue_console.h: a task manager in a console
// window, for when no window can be made at all.)
//
// Two copies of the program take part. The one that was asked (the watcher) starts another on the
// new desktop (the copy shown there), switches to it once its window is up, and waits. Whatever
// happens then, there is a way back that does not hang on one call or one process:
//
//   - the copy shown ends, crashes or stops responding: the watcher takes the user back. Windows
//     refuses to switch desktops while the computer is locked, so it goes on trying until the user is
//     seen to be somewhere else;
//   - the watcher ends, or does nothing although it should: a thread of its own in the copy shown,
//     which does not depend on that copy's window, takes the user back the same way;
//   - both are gone: the next copy that is started finds the user on a desktop nobody looks after
//     and takes them back (leaveOrphaned).
#pragma once

#include "core/common.h"
#include "core/resilience.h"
#include "views/executor.h"

namespace app::rescue {

// ---------------------------------------------------------------- the watcher
struct Opening {
    tw::u32 selectPid = 0;   // a process to show selected there (the program that was in the way), 0 for none
    bool safeGraphics = false;
    tw::RecoveryRung recover = tw::RecoveryRung::Everything;   // the rung of the recovery ladder this copy runs on
    std::wstring arguments;   // what the copy shown is given on its command line besides (App::rescueArguments)
    // Runs once, on another thread, when the user is back (or never left): why the rescue screen did
    // not work, or nothing.
    std::function<void(const std::wstring& problem)> closed;
};
// Opens the rescue screen. The calling copy stays where it is and watches over the other one, on a
// thread of `workers`. False: it is open already, or there is no thread to watch over it - then it
// is not opened at all (and `closed` says so).
bool open(Opening how, const std::shared_ptr<Executor>& workers);
bool isOpen();

// ---------------------------------------------------------------- the copy shown there
// What the watcher has told this copy on its command line: which opening of the rescue screen it
// belongs to, the process that watches ("<id>:<creation time>"), and the desktop to go back to.
// `close` asks this copy's window to close; it is called from another thread. Call once, before
// there is a window. False: these are not the words of a watcher, and there is no way back to offer.
bool beginChild(const std::wstring& id, const std::wstring& parent, const std::wstring& returnDesktop,
                std::function<void()> close);
void childOnScreen();   // the window is up: the watcher may switch to it now
void childBeat();       // "still responding", a few times a second, from the window's thread
void leave();           // take the user back to their desktop
// The process that watches over this copy (0: none). Ending it from the rescue screen ends the stay
// there: the user is taken back at once.
tw::u32 watcherPid();

// ---------------------------------------------------------------- any copy
// The desktop the user is looking at right now ("": Windows does not say; it shows one of its own).
std::wstring inputDesktopName();
// The user is on a rescue screen, and there is a window to be seen on it.
bool somethingShown();
// The user, or this copy itself, is on a rescue screen that nobody looks after any more: back to
// the normal desktop. Call before there is a window, in a copy that has found no other one running.
void leaveOrphaned();

}   // namespace app::rescue
