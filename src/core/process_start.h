// The one way this program creates a process for the user. It takes kernel32 and nothing else: no other
// part of this program, no allocation, no Explorer. So it works in the rescue console, which must be
// able to do without all of these, as well as in core/process_launch.h, which adds what does not.
#pragma once

#include <windows.h>

namespace tw {

// C:\x, \\server\share\x or \\?\...: a path that means the same whatever the current folder is.
inline bool isFullPath(const wchar_t* path) {
    if (!path || !path[0]) return false;
    if (path[0] == L'\\' && path[1] == L'\\') return true;
    return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

struct ProgramStart {
    const wchar_t* program = nullptr;   // the program file: a full path, or nothing is started (ERROR_BAD_PATHNAME)
    wchar_t* commandLine = nullptr;     // begins with the program in quotes; Windows may write to it
    const wchar_t* folder = nullptr;    // the folder it starts in; null: this program's
    void* environment = nullptr;        // name=value pairs as CreateProcess takes them; null: this program's
    wchar_t* desktop = nullptr;         // e.g. "WinSta0\Default"; null: this program's
    DWORD flags = 0;                    // CREATE_NEW_CONSOLE and the like, besides the ones that are always set
};

// The process is made by `create(flags, STARTUPINFOW&, PROCESS_INFORMATION&)`, which calls one of the
// CreateProcess functions with what `how` says and returns its answer. Returns ERROR_SUCCESS, or why not.
template <class Create>
DWORD startProgramWith(const ProgramStart& how, DWORD* pid, Create&& create) {
    if (!isFullPath(how.program)) return ERROR_BAD_PATHNAME;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = how.desktop;
    PROCESS_INFORMATION pi{};
    // CREATE_DEFAULT_ERROR_MODE: this program keeps Windows' error boxes away from itself (see
    // armCrashRecovery), and a new process would inherit that: it would fail without a word.
    const DWORD flags = how.flags | CREATE_DEFAULT_ERROR_MODE | (how.environment ? CREATE_UNICODE_ENVIRONMENT : 0);
    if (!create(flags, si, pi)) {
        const DWORD err = GetLastError();
        return err ? err : ERROR_GEN_FAILURE;
    }
    if (pid) *pid = pi.dwProcessId;
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    return ERROR_SUCCESS;
}

// With this program's own rights.
inline DWORD startProgram(const ProgramStart& how, DWORD* pid = nullptr) {
    return startProgramWith(how, pid, [&how](DWORD flags, STARTUPINFOW& si, PROCESS_INFORMATION& pi) {
        return CreateProcessW(how.program, how.commandLine, nullptr, nullptr, FALSE, flags, how.environment, how.folder,
                              &si, &pi);
    });
}

}   // namespace tw
