// The part of a change that needs administrator rights, done by a second copy of the program that
// Windows starts with them, and its report back to the copy that asked. Used by the installer
// (core/install.h) and the boot capture switch (core/bootcapture.h).
#pragma once

#include "core/common.h"

namespace tw {

// What became of the elevated copy, and what it said.
struct ElevatedRun {
    enum class End : u8 {
        NotStarted,     // nothing was changed
        Declined,       // the person at the screen said no: nothing was changed
        Finished,       // it ran to its end: exitCode
        StillRunning,   // it was given up on, but goes on, and may yet do what it was started for: process
        Unknown,        // it was started, but Windows gave no means to follow it
    };
    End end = End::NotStarted;
    DWORD exitCode = 0;
    Handle process;
    bool reported = false;           // its report arrived, whole
    std::vector<std::wstring> log;   // from the report: a line for each thing it did
    std::wstring error;              // why it cannot be called done, in words; empty: it is done
};

// Starts a copy of this program with administrator rights (Windows asks the person at the screen)
// and the given arguments, waits for it a few minutes at most, and collects what it reported
// through reportElevatedResult(), over a pipe only the two of them can use. It counts as done only
// when the copy said so and its exit code agrees. Blocks while the question is on screen: call from
// a background thread.
ElevatedRun runElevated(const std::wstring& args);
// The same for a caller that needs only the lines, which are added to `log`, and the error.
std::wstring runElevatedSelf(const std::wstring& args, std::vector<std::wstring>& log);

// The window an administrator question should belong to: the one of ours that is in front, null when
// none is. Without an owner Windows may put the question behind other windows, as a button that
// flashes in the taskbar.
HWND elevationOwner();

// The one way this program has something started with administrator rights: Windows asks the person at the
// screen first, in front of our window. Blocks while the question is there.
struct AdministratorStart {
    const wchar_t* file = nullptr;   // a program or a document, by its full path
    const wchar_t* arguments = nullptr;
    const wchar_t* folder = nullptr;   // where it starts; null: this program's current folder
    int show = SW_SHOWNORMAL;          // how its window first appears
};
// ERROR_SUCCESS, ERROR_CANCELLED when the person said no, ERROR_MOD_NOT_FOUND without a shell, or why else not.
// `process` (may be null) receives the new process, if Windows hands out a handle to it.
DWORD startAsAdministrator(const AdministratorStart& how, Handle* process = nullptr);

// Is this the name of a pipe that runElevated() makes: "TaskWarden-report-" and 32 lower-case hex digits?
bool validPipeName(const std::wstring& name);

// The elevated copy's side: the pipe it was told to report through (--report-pipe; only a name
// this program made is accepted: see validPipeName), and the report itself. (The build script makes
// such a pipe as well, to show what an installation did: build.ps1.) The first is called once at most,
// from main, before the report: any other call is a mistake in the program and ends it (core/set_once.h).
void setElevatedReportPipe(const std::wstring& name);
void reportElevatedResult(const std::vector<std::wstring>& log, const std::wstring& error);

}   // namespace tw
