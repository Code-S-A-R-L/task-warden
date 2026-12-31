// The last resort: a task manager in a console window.
//
// It calls functions of ntdll and kernel32 only, and what it cannot do without is memory that is part of
// the program itself, so it still runs when the windowing system, the security library, the heap or the
// display are in trouble, and when Windows has no memory left to give (it then shows the processes
// this user may ask about, without their thread and handle counts). It lists processes and can end them (alone or
// with everything they started), suspend and resume them, and start a program - enough to get a
// computer back from a misbehaving application.
//
// One at a time per process: the memory is there once. A second one, while the first is still at work, is
// turned away (kRescueNoAccess, and kRescueNoList from rescueEnd).
#pragma once

#include <cstddef>

namespace tw {

// ---------------------------------------------------------------- the console
constexpr int kRescueQuit = 0;        // the user quit, or closed the window
constexpr int kRescueNoConsole = 2;   // there is no console, and none could be made
constexpr int kRescueNoAccess = 3;    // there is one, but its keyboard or its screen could not be opened

// Runs until the user quits and returns one of the codes above, for the process to exit with. Before
// a code other than kRescueQuit it says what is wrong wherever it still can: on the screen of the
// console, or else on the standard error output.
//
// `reason` (may be null) says why we are here and is shown under the title. With `allocate` a console
// window is created first (if there is none): that is how the windowed program uses it; the command-line
// tool runs it in the console it already has, which gets its screen, title and settings back afterwards.
int runRescueConsole(const wchar_t* reason, bool allocate);
// Before runRescueConsole, by a program that set memory aside while it was healthy (the windowed
// program's emergency reserve): the console reads the kernel's list of processes into this block
// instead of asking Windows for one. It must stay valid for as long as the console runs.
void lendRescueConsole(void* block, size_t bytes);

// ---------------------------------------------------------------- without the console
constexpr int kRescueEnded = 0;       // done, or with `dryRun`: would have been done
constexpr int kRescueRefused = 1;     // Windows refused, for this process or for one of its children
constexpr int kRescueNoProcess = 2;   // there is no such process, or it has ended by itself
constexpr int kRescueVital = 3;       // left alone: Windows cannot run without it, or it is this program itself
constexpr int kRescueNoList = 4;      // the list of processes could not be read
constexpr int kRescueUnsure = 5;      // left alone: Windows will not say whether it can run without it

// What the console's K and T keys do, for one process given by id and without the console (for scripts,
// and so that this path can be tested): ends it, or it and everything it started. Where the console would
// ask whether to go ahead with a process that may be vital, this leaves it alone. `dryRun`: end nothing,
// only say what would happen. Returns one of the codes above. `message` (may be null) receives the
// sentence the console would have shown, cut off at `cap` - 1 characters; it is never longer than 200.
int rescueEnd(unsigned pid, bool tree, bool dryRun, wchar_t* message, int cap);

}   // namespace tw
