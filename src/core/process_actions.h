// What Task Warden does to other programs: ending, suspending, restarting, changing priority and the
// rest, for processes and for single threads.
//
// Each action is carried out on the process a ProcRef names and no other: the process is opened,
// checked to be that one, and acted on through that same handle. All of them open it the same way
// (with the debug privilege when that helps), refuse for the same reasons and say so in the same
// words. They can take a moment - ending a program that resists takes seconds - so call them from a
// background thread.
#pragma once

#include "core/process.h"

namespace tw {

// What a process is to whoever is about to act on it.
enum class TargetKind : u8 {
    Ordinary,
    Self,         // this program
    Critical,     // Windows, or the user's session, cannot run without it (see facts::isVital)
    Protected,    // Windows lets no program touch it
    NotAProgram   // a row that stands for no process (idle time, interrupts)
};
TargetKind targetKind(const ProcRow& row);

enum class ActionFailure : u8 {
    None,
    Gone,                 // it has exited, or its number belongs to another process by now
    NeedsAdministrator,   // refused to this copy; one with administrator rights may succeed
    Denied,               // refused although this copy has administrator rights
    Protected,            // refused to every program
    Critical,             // Windows cannot run without it, and the caller did not say to go ahead
    Self,                 // it makes no sense for Task Warden itself
    Unsupported,          // not possible on this computer or with this Windows
    HalfDone,             // something was changed, but not all of it: the text says what
    Other                 // whatever `error` says
};

struct [[nodiscard]] ActionResult {
    ActionFailure failure = ActionFailure::None;
    DWORD error = 0;     // the Windows error behind it, when there is one
    std::wstring text;   // for people: whole sentences, which can stand alone or follow "Could not end x: "
    bool ok() const { return failure == ActionFailure::None; }
};

namespace action {

// Whether an action that would take Windows down with it may go ahead. There is no default: whoever
// calls has to have asked the user, or to have decided.
enum class IfCritical : u8 { Refuse, GoAhead };

// Ending a process escalates as far as Windows lets an ordinary program go: directly; with the debug
// privilege (administrators); by unlocking a process that denies its own user; all of its threads,
// if every one of them may be ended; and by asking the window manager to end the owner of its windows.
ActionResult terminate(const ProcRef& target, IfCritical critical, u32 exitCode = 1);
// Ends several processes as one: all are frozen first, so programs that restart each other or keep
// spawning cannot, then each is ended. Returns how many ended; `results` gets one entry per target.
// This program itself, if it is among them, is never frozen and is ended last: frozen, it could
// neither end the others nor thaw the ones that would not end.
int terminateAll(const std::vector<ProcRef>& targets, IfCritical critical,
                 std::vector<ActionResult>* results = nullptr);

// Ends a process (by the same steps as terminate()) and starts its program again: the same program
// file, command line, working folder and environment - and as the same user with the same rights,
// on the user's desktop. The new process gets a copy of the old one's token, never this program's:
// restarting something from an elevated Task Warden must not hand it administrator rights, and its
// command line (which is its own to write) is never run with rights it did not have. Nothing is ended
// unless everything needed to start it again is in hand, its environment in full; and nothing is
// started while the old process is still there. Refused for critical processes. Takes up to a few
// seconds.
ActionResult restart(const ProcRef& target, const std::wstring& program, const std::wstring& commandLine);

// never this program: nothing would be left to resume it
ActionResult suspend(const ProcRef& target, IfCritical critical);
ActionResult resume(const ProcRef& target);
ActionResult setPriority(const ProcRef& target, u32 priorityClass);

// Which logical processors a process may use, one bit each. Unsupported on a computer whose
// processors Windows divides into groups (more than 64 of them): one number cannot say it there.
ActionResult affinity(const ProcRef& target, u64& processMask, u64& systemMask);
ActionResult setAffinity(const ProcRef& target, u64 mask);

// Efficiency mode: Windows runs the program on slower, cheaper processor time, behind everything
// else. Switching it off gives back the priority the program had when it was switched on here.
ActionResult setEfficiencyMode(const ProcRef& target, bool on);
ActionResult trimWorkingSet(const ProcRef& target);

// Writes a memory dump for a debugger. An existing file of that name is replaced only by a finished
// dump. A dump of a process with more rights than the user's own programs contains what those
// rights protect, so the file is made readable for administrators and Windows only. `note`
// receives something the user should know about a dump that was written, or "".
ActionResult writeDump(const ProcRef& target, const std::wstring& file, bool fullMemory, std::wstring* note = nullptr);

// Asks the program's windows to close, as their close button does.
struct CloseRequest {
    int asked = 0;         // windows that got the request
    int refused = 0;       // windows Windows did not let us ask (they belong to a program with more rights)
    ActionResult result;   // not ok: the process or its windows could not be looked at, or every window was refused
};
CloseRequest closeWindows(const ProcRef& target);
bool bringToFront(const ProcRef& target);

// One window of another program. Like process ids, window handles are given out again: nothing is
// done unless the window is still there and still belongs to `owner`. Close asks, as the window's
// close button does; the program may ask back, or refuse.
enum class WindowAction : u8 { ToFront, Minimize, Close };
ActionResult window(HWND hwnd, const ProcRef& owner, WindowAction what);

// Thread actions: on the thread that has that id, belongs to that process and was created then.
// Suspending or ending a thread of this program itself is refused.
ActionResult terminateThread(const ThreadRef& target);
ActionResult suspendThread(const ThreadRef& target);
ActionResult resumeThread(const ThreadRef& target);

}   // namespace action

// Is the process behind an open handle the one `target` names? While the handle is held its id
// cannot go to another process, so what is then done through the handle, or by id, is done to it.
bool isSameProcess(HANDLE process, const ProcRef& target);

const wchar_t* priorityClassName(u32 priorityClass);

// ---------------------------------------------------------------- the same, text only
// For callers that only show what went wrong: the text of the result, empty for success. Nothing is
// refused here for being critical: these callers have asked the user themselves.
inline std::wstring terminateProcess(const ProcRef& target, u32 exitCode = 1) {
    return action::terminate(target, action::IfCritical::GoAhead, exitCode).text;
}
int terminateProcesses(const std::vector<ProcRef>& targets, std::vector<std::wstring>* errors = nullptr);
inline std::wstring restartProcess(const ProcRef& target, const std::wstring& program,
                                   const std::wstring& commandLine) {
    return action::restart(target, program, commandLine).text;
}
inline std::wstring suspendProcess(const ProcRef& target) {
    return action::suspend(target, action::IfCritical::GoAhead).text;
}
inline std::wstring resumeProcess(const ProcRef& target) {
    return action::resume(target).text;
}
inline std::wstring setProcessPriority(const ProcRef& target, u32 priorityClass) {
    return action::setPriority(target, priorityClass).text;
}
inline std::wstring setProcessAffinity(const ProcRef& target, u64 mask) {
    return action::setAffinity(target, mask).text;
}
bool getProcessAffinity(const ProcRef& target, u64& processMask, u64& systemMask);   // false: GetLastError() says why
inline std::wstring setEfficiencyMode(const ProcRef& target, bool enable) {
    return action::setEfficiencyMode(target, enable).text;
}
inline std::wstring trimWorkingSet(const ProcRef& target) {
    return action::trimWorkingSet(target).text;
}
inline std::wstring createProcessDump(const ProcRef& target, const std::wstring& file, bool fullMemory) {
    return action::writeDump(target, file, fullMemory).text;
}
inline std::wstring terminateThread(const ThreadRef& target) {
    return action::terminateThread(target).text;
}
inline std::wstring suspendThread(const ThreadRef& target) {
    return action::suspendThread(target).text;
}
inline std::wstring resumeThread(const ThreadRef& target) {
    return action::resumeThread(target).text;
}
// windows that got the request
inline int closeProcessWindows(const ProcRef& target) {
    return action::closeWindows(target).asked;
}
inline bool bringProcessToFront(const ProcRef& target) {
    return action::bringToFront(target);
}

}   // namespace tw
