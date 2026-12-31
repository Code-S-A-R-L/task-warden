// Installing Task Warden: a fixed home in Program Files, so that what Ctrl+Shift+Esc and the sign-in
// entry start does not depend on wherever a copy happened to be run from.
//
//   machine part (administrator rights): the files, the entry under Apps, the Start menu shortcut,
//                                         and which program Windows starts instead of Task Manager
//   user part (no rights needed):         the sign-in entry
#pragma once

#include "core/buildinfo.h"
#include "core/machine.h"

namespace tw {

// (Where all of this goes, and whether it may be done at all: core/machine.h. A test has a machine of its own.)
std::wstring installDir();         // %ProgramFiles%\Task Warden
std::wstring installedExePath();   // the windowed program there, whether or not it exists
// This process was started from there: from a folder that takes administrator rights to change.
bool runningInstalledCopy();
struct InstalledCopy {
    bool present = false;    // there is a copy
    bool readable = false;   // ... and its file says which build it is:
    BuildId id;
};
InstalledCopy installedCopy();

// The first argument Windows passes when it starts Task Warden in place of Task Manager: it is
// part of the registration (which only an administrator can write), so the program that asked
// for Task Manager can neither supply nor remove it.
const wchar_t* standInMarker();

// What Windows starts when Task Manager is asked for (Ctrl+Shift+Esc, the taskbar menu).
enum class TaskManagerRole : u8 {
    Windows,        // Task Manager itself
    Installed,      // the installed copy of Task Warden
    OtherCopy,      // a copy of Task Warden somewhere else
    MissingCopy,    // a copy of Task Warden that is gone: asking for Task Manager does nothing
    OtherProgram,   // a program that is not ours (another task manager)
};
struct TaskManagerStandIn {
    TaskManagerRole role = TaskManagerRole::Windows;
    std::wstring program;   // its path; empty for Task Manager itself
};
TaskManagerStandIn currentTaskManager();
// The same in parts, for callers that want one fact.
std::wstring taskManagerStandIn();   // the program's path; empty: Task Manager itself
bool isTaskManagerReplaced();        // by a copy of Task Warden that exists
bool taskManagerStandInBroken();     // by a copy of Task Warden that is gone: the key does nothing
// Direct change, for a process that already has the rights. On: it points at the installed copy and
// at no other. Windows starts Task Manager - and its stand-in - with administrator rights without
// asking, so the stand-in must be a file that takes those rights to change. What stood in before is
// remembered. Off: only a stand-in of ours is removed, and what stood in before it gets the place
// back if it is still there. Empty on success, else an error message.
std::wstring setTaskManagerReplaced(bool replace);

bool isAutoStartEnabled();                // the sign-in entry names a copy that exists
std::wstring setAutoStart(bool enable);   // the installed copy when there is one, this copy otherwise

// Keep: if it names a copy of Task Warden now, it names the installed one afterwards
enum class TaskMgrChoice { Keep, On, Off };

// The machine part, for a process that has the rights it needs. Each appends what it did to `log`
// and returns an error message, or nothing. Installing puts both program files in place or neither;
// an error after that says that they are in place and what is not.
std::wstring installMachine(TaskMgrChoice taskmgr, std::vector<std::wstring>& log);
std::wstring uninstallMachine(std::vector<std::wstring>& log);

// The whole thing from an ordinary process: Windows is asked for administrator rights for the
// machine part (it runs in a copy of this program started with --install or --uninstall and
// --machine-only), then the user part is done here. Blocks while the question is on screen: call
// from a background thread.
std::wstring installFromHere(TaskMgrChoice taskmgr, std::vector<std::wstring>& log);
std::wstring uninstallFromHere(std::vector<std::wstring>& log);
// The Settings switch. On: install (the replacement must name a copy with a fixed home) and point
// Ctrl+Shift+Esc at it. Off: only give Ctrl+Shift+Esc back; nothing is uninstalled.
std::wstring setTaskManagerFromHere(bool replace, std::vector<std::wstring>& log);

}   // namespace tw
