// The parts of core/startup that only work on text and bytes: which program a command line names,
// what a shortcut file says, what a StartupApproved value means. They touch neither files nor the
// registry, so a test can hand them anything. What they are given was written by whoever installed a
// start-up entry: any length, any content.
#pragma once

#include <functional>

#include "core/common.h"

namespace tw::startupparse {

// ---------------------------------------------------------------- command lines
bool isDrivePath(std::wstring_view p);   // C:\... or C:/...
bool isUncPath(std::wstring_view p);     // \\server\...
// without blanks around it, and without quotes when it is quoted as a whole
std::wstring unquote(std::wstring_view s);

// What finding a program needs to know about the machine.
struct ProgramLookup {
    std::function<std::wstring(const std::wstring&)> expand;   // fills in %variables%
    std::function<bool(const std::wstring&)> exists;           // there is an ordinary file under this full path
    // the full path registered for "name.exe" under App Paths, or empty
    std::function<std::wstring(const std::wstring&)> appPath;
    std::vector<std::wstring> searchDirs;   // where a bare name is looked for, in this order
};

// What may be the program in a command line, in the order in which CreateProcess tries it. A
// quoted program is one candidate. An unquoted one may itself contain blanks
// ("C:\Program Files\App\app.exe /x"), so every blank ends a candidate - up to the first character
// that no path contains, and up to a limit: each one costs a look at the disk.
std::vector<std::wstring> programCandidates(std::wstring_view commandLine);

// One candidate the way CreateProcess and ShellExecute resolve it: as given, with ".exe" appended,
// and for bare names along the search directories and through App Paths. Empty: not found, or a
// network path, which is not looked at (a dead server can block for seconds).
std::wstring findProgram(const std::wstring& candidate, const ProgramLookup& lookup);

// Best-effort program of a command line. Wrappers (rundll32, cmd /c, ...) resolve to the wrapper
// itself. When nothing exists on disk the most plausible path is still returned, so that a dangling
// entry shows what it used to point at.
std::wstring resolveProgram(const std::wstring& commandLine, const ProgramLookup& lookup);

// A program of Windows that runs whatever it is told to (cmd, rundll32, a script host): that it is
// Windows' own says nothing about what it does.
bool runsOtherCode(std::wstring_view fileName);

bool isClassId(std::wstring_view s);   // {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}

// ---------------------------------------------------------------- StartupApproved values
// Task Manager's switch for an entry. REG_BINARY, 12 bytes: a flag byte (even: enabled, 02 or 06;
// odd: disabled, 03 or 07), three zero bytes, and the FILETIME at which the entry was disabled.
using ApprovedValue = std::array<u8, 12>;
// anything that is not such a value counts as enabled, as it does for Windows
bool approvedSaysEnabled(DWORD type, const u8* data, size_t size);
ApprovedValue approvedValue(bool enabled, u64 now);

// ---------------------------------------------------------------- shortcut files
struct Shortcut {
    std::wstring target;   // may contain %variables%; empty when it names something other than a file
    std::wstring arguments;
};
// Reads a .lnk file (MS-SHLLINK) without the shell. False when it is not one, or is damaged.
bool parseShortcut(const u8* data, size_t size, Shortcut& out);

}   // namespace tw::startupparse
