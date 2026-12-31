// Where the Windows taskbar is and what is on it, for a readout that sits in its free space.
//
// Windows 11 has no supported way to put a program's own content into the taskbar (the "toolbars"
// of earlier versions are gone). What this module supports instead is a separate small window
// kept over the free part of the taskbar, just left of the notification area. That takes knowing:
//   - where the taskbar and its notification area are (their windows say so: no rights needed);
//   - where the taskbar's own buttons end, so that nothing is ever put over one. Those buttons
//     are not windows any more; their positions are read through UI Automation, the interface
//     Windows provides for reading another program's user interface.
// Nothing here injects code into Explorer, attaches to it, or changes any of its windows. Only a
// taskbar that belongs to the shell is looked at: any program can make windows with those names.
#pragma once

#include "core/common.h"

namespace tw {

struct TaskbarPlace {
    bool found = false;   // there is a taskbar (Explorer is running)
    HWND bar = nullptr;
    RECT barRect{};           // the taskbar, in screen pixels
    RECT trayRect{};          // the notification area; its left edge is where the "show hidden icons" arrow sits
    bool horizontal = true;   // along the bottom or top of the screen
    bool onScreen = false;    // not slid away by auto-hide
    u32 dpi = 96;
};
// Asks the window manager only: quick, never waits for Explorer, and safe on the UI thread.
TaskbarPlace locateTaskbar();

// Windows draws the taskbar light: dark text is needed on it. The setting is that of the person at
// the screen (the user Explorer runs as), who need not be the one this program runs as. Reads the
// registry: ask when Windows announces a change of colours, not for every picture.
bool taskbarIsLight(HWND bar);

// Does a window of another program lie in front of the taskbar over all of `area` (screen pixels)?
// A program that fills the screen does. Whatever is put on the taskbar there would then float over
// that program instead. `except`: a window of our own to leave out of the question.
bool taskbarCoveredAt(HWND bar, const RECT& area, HWND except);

// The right-hand edge (screen pixels) of the last thing on the taskbar that lies left of the
// notification area: its last button. Read through UI Automation, which calls into Explorer and
// waits for its answer (a few seconds at most, not at all when Explorer is known to hang): call it
// from a background lane, never from the UI thread, and not from a thread that has set up COM for a
// user interface (an apartment). False when it could not be read (then nothing is known about where
// the buttons are).
bool taskbarButtonsEnd(HWND bar, LONG trayLeft, LONG& buttonsEnd);

}   // namespace tw
