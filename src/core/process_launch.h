// Starting programs, and opening files and web addresses, for the user.
//
// Two rules hold for everything that is started from here:
//  - It gets the rights that were asked for. A copy of Task Warden with administrator rights does not
//    pass them on by accident: what the user opens gets the user's ordinary rights, unless the
//    caller says "administrator". When ordinary rights cannot be had, nothing is started and the
//    text says why.
//  - It is started by its full path. A name without a folder is looked up in the places where
//    Windows and installed programs are, never beside this program or in the current folder, where
//    anybody may have put a file of that name.
//
// Except for startProgram() and startProgramAs(), these functions go through the shell (Explorer, COM)
// and can block for as long as it likes, or for as long as an administrator prompt is on screen: call
// them from a background thread.
#pragma once

#include "core/common.h"
#include "core/process_start.h"

namespace tw {

// startProgram() (core/process_start.h) with the rights of somebody else: `token` says whose. Null:
// this program's own. Takes advapi32 and the right to impersonate.
DWORD startProgramAs(HANDLE token, const ProgramStart& how);   // ERROR_SUCCESS, or why not

// What a typed command line names.
struct CommandTarget {
    std::wstring file;   // the full path of a program, document or folder - or an address
    std::wstring arguments;
    bool address = false;   // https:, ms-settings:, shell: and the like: only the shell knows what it is
};
// Finds it: a path (quoted, or with spaces: the longest part of the line that exists), or a name,
// which is looked up in System32, the Windows folder, the registered programs ("App Paths") and
// the search path. With `forAdministrator` only in places that take administrator rights to change:
// not the search path and not the user's own registrations. `folder` is where a relative path
// starts; without one it names nothing. False when there is no such thing.
bool resolveCommand(const std::wstring& typed, bool forAdministrator, const std::wstring& folder, CommandTarget& out);

// ---------------------------------------------------------------- what the user asked for
enum class LaunchRights : u8 { User, Administrator };

enum class LaunchFailure : u8 {
    None,
    Nothing,   // nothing was named
    NotFound,
    Declined,   // the user said no to the administrator prompt
    NoShell,    // it takes Explorer, which is not running, does not answer or cannot be reached from here
    Other       // whatever `error` says
};

struct [[nodiscard]] LaunchResult {
    LaunchFailure failure = LaunchFailure::None;
    DWORD error = 0;     // the Windows error behind it, when there is one
    std::wstring text;   // for people: whole sentences
    bool ok() const { return failure == LaunchFailure::None; }
};

namespace launch {

// Runs a command line as the original Task Manager's "Run" does: a program directly, so that it works
// when Explorer is not running; documents, folders and addresses through the shell.
// LaunchRights::User means the user's ordinary rights also when this copy has administrator rights.
LaunchResult run(const std::wstring& commandLine, LaunchRights rights, const std::wstring& folder = L"");
// A program that comes with Windows, by its file name in System32 and from nowhere else ("mmc.exe"),
// or a console of its own ("services.msc"), with the user's ordinary rights.
LaunchResult systemTool(const std::wstring& name, const std::wstring& arguments = L"");
// a web address (http, https), with the user's ordinary rights
LaunchResult openAddress(const std::wstring& address);
LaunchResult showInFolder(const std::wstring& path);                 // a folder window with the file selected
LaunchResult showProperties(const std::wstring& path, HWND owner);   // the shell's property sheet of a file
// another copy of this program, with administrator rights
LaunchResult restartAsAdministrator(const std::wstring& arguments);

}   // namespace launch

std::wstring urlEncode(std::wstring_view text);   // as a part of a web address: UTF-8, everything unusual as %XX

// ---------------------------------------------------------------- the same, text only
// For callers that only show what went wrong: the text of the result, empty for success.
inline std::wstring openFileLocation(const std::wstring& path) {
    return launch::showInFolder(path).text;
}
inline std::wstring openFileProperties(const std::wstring& path, HWND owner) {
    return launch::showProperties(path, owner).text;
}
inline std::wstring runCommand(const std::wstring& commandLine, bool asAdministrator,
                               const std::wstring& folder = L"") {
    return launch::run(commandLine, asAdministrator ? LaunchRights::Administrator : LaunchRights::User, folder).text;
}
inline std::wstring runSystemTool(const std::wstring& name, const std::wstring& arguments = L"") {
    return launch::systemTool(name, arguments).text;
}
// Opens a web search for `query` in the user's browser. Which service gets to see what is searched for
// is the caller's to say: `address` is that service's search address, up to where the text goes.
inline constexpr wchar_t kDefaultSearchAddress[] = L"https://www.google.com/search?q=";
inline std::wstring searchOnline(const std::wstring& query, const std::wstring& address = kDefaultSearchAddress) {
    return launch::openAddress(address + urlEncode(query)).text;
}
inline bool relaunchElevated(const std::wstring& arguments) {
    return launch::restartAsAdministrator(arguments).ok();
}

}   // namespace tw
