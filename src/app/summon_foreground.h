// Other programs' windows, as far as this program has to do with them: which one lies over ours,
// which one fills the screen, how to get in front of it, and whether the screen really shows us.
//
// What Windows documents for this is used first. The few steps that rest on something undocumented
// or discouraged are all in summon_foreground.cpp, each behind one function that says what it rests
// on and what happens when it is not there (any more).
//
// Everything here asks the window manager's own tables and sends no message to another program:
// it is safe on the UI thread, also while that program hangs. (pushAside() is the exception, and
// does its work on a thread of its own.)
#pragma once

#include "ui/canvas.h"
#include "views/executor.h"

namespace app {

// Is this one of Windows' own surfaces - the desktop, the taskbar - or a stand-in ("ghost") for a
// hung window that could not be traced back to that window? Never "a program in the way".
bool isShellSurface(HWND w);

// Has the program behind it stopped responding? Also when `w` is the stand-in shown for its window.
bool isHung(HWND w);

// Does its rectangle reach over the whole of the monitor it is on? True for a full-screen program,
// and for a maximized window wherever no taskbar takes a strip of the screen.
bool reachesOverItsMonitor(HWND w);
// The same, and it is not an ordinary maximized window: a program in full screen.
bool fillsItsScreen(HWND w);

// The window of another program that lies in front of `me` and hides a good part of it, or null.
// Being the foreground window is not the same as being visible: a topmost window can lie over us
// without having the focus.
HWND windowCovering(HWND me);

// Is `me` most likely entirely behind one window of another program? A guess, on the side of "no":
// windows that are layered, let clicks through, have a shape of their own or are cloaked do not
// count, and without the compositor (which knows what is cloaked) nothing does. It can still be
// wrong: Windows does not tell whether a window lets what is behind it show through its background
// (acrylic, glass). So a caller may draw us less often on a "yes", not stop drawing.
bool hiddenBehind(HWND me);

// Is the desktop this program's windows are on the one the user is looking at? It is not while the
// computer is locked, the session is disconnected, or Windows asks for administrator rights.
bool onInputDesktop();

// A window of another program and whose it was when it was noted. Window handles are used again
// for other windows once a window is gone.
struct ForeignWindow {
    HWND window = nullptr;
    DWORD pid = 0, thread = 0;

    static ForeignWindow note(HWND w);
    bool still() const;   // the handle still means that window's thread and process
    explicit operator bool() const { return window != nullptr; }
};

// Gets a window that no longer responds out of the way, on a thread of `workers` and without waiting
// for the window to answer.
void pushAside(const ForeignWindow& w, Executor& workers);

// Puts `me` in front of everything and gives it the keyboard, against Windows' reluctance. (`workers`: the
// last way of asking takes a thread of its own.)
struct ForegroundResult {
    bool inFront = false;
    bool pressedAlt = false;   // an ALT press was made on the user's behalf; it must not open our window menu
};
ForegroundResult forceForeground(HWND me, Executor& workers);

// Is what we drew really what the screen shows where our window is? No question put to the window
// manager answers this: a hung program that owns the display in exclusive full screen leaves us
// "in front" as far as Windows is concerned, and invisible. So a few strips of the screen are read
// back and compared with `frame`, the frame the window was last given.
enum class OnScreen {
    Yes,
    No,
    // the screen could not be read: Windows refuses (which it does for no ordinary window in
    // front), or has no handle or memory left to read it with
    Unreadable,
    Unknown,   // there was nothing to compare: no frame of ours yet, or too little of the window on a monitor
};
OnScreen compareWithScreen(HWND me, const ui::Canvas& frame);

}   // namespace app
