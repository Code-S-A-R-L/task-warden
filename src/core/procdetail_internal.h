// Shared by the parts of the per-process inspection (procdetail_*.cpp) and used by nothing else:
// how a failure is recorded, how the inspected process is opened, and how its memory is read.
// See procdetail.h for what the module offers.
#pragma once

#include "core/nt.h"
#include "core/procdetail.h"

namespace tw::procdetail {

using nt::NTSTATUS;

// ---------------------------------------------------------------- results
// Each records why something failed and returns false, so that "say why and give up" is one statement.
bool fail(InspectResult& r, InspectFailure why, std::wstring message, u32 systemError = 0);
bool failWin32(InspectResult& r, DWORD error);   // (take GetLastError() before calling anything else)
bool failStatus(InspectResult& r, NTSTATUS status);
bool failExited(InspectResult& r);

// Runs the body of a public function: `body(InspectResult&)` returns whether it worked. Nothing may
// throw out of the public functions; running out of memory is the only expected reason, and
// anything else (a mistake in here, a callback of the caller that throws) says what it was.
// This catches C++ exceptions. A library that cannot be loaded raises something else: whoever
// calls into user32, advapi32 and the like asks haveDll() first.
template <class F>
InspectResult guarded(F&& body) noexcept {
    InspectResult r;
    try {
        if (body(r) || !r.ok()) return r;
        r.failure = InspectFailure::Other;
        r.message = L"Unexpected internal error.";
        return r;
    } catch (const std::bad_alloc&) {
        r.failure = InspectFailure::OutOfMemory;
        try {
            r.message = L"Out of memory.";
        } catch (...) {}
    } catch (const std::exception& e) {
        r.failure = InspectFailure::Other;
        try {
            r.message = L"Unexpected internal error: " + widen(e.what());
        } catch (...) {}
    } catch (...) {
        r.failure = InspectFailure::Other;
        try {
            r.message = L"Unexpected internal error.";
        } catch (...) {}
    }
    r.incomplete.clear();
    return r;
}

// ---------------------------------------------------------------- the inspected process
// Opens the process `target` names with `access`, or with `fallbackAccess` (0 = none) where that is
// refused. Empty, with the reason in `r`, when it cannot be opened or is another process by now.
Handle openInspected(const ProcRef& target, DWORD access, DWORD fallbackAccess, InspectResult& r);
bool hasExited(HANDLE process);
std::wstring processImageName(HANDLE process);   // file name of its program, "" when it cannot be told
std::wstring processImageName(u32 pid);
constexpr DWORD kUsualPathChars = 1024;
constexpr DWORD kLongestPathChars = 32768;   // the longest path Windows has, with its terminator

// Reads as much as possible; a range that crosses an unreadable page yields the readable prefix.
size_t readRemotePartial(HANDLE process, u64 address, void* buffer, size_t size);

template <class T>
bool readRemoteValue(HANDLE process, u64 address, T& value) {
    SIZE_T got = 0;
    return address && ReadProcessMemory(process, (LPCVOID)address, &value, sizeof(T), &got) && got == sizeof(T);
}

// A string of `bytes` bytes, a length the target supplied as 16 bits: at most 32,767 characters,
// and never past a zero character, where whatever uses the string would stop as well.
std::wstring readRemoteString(HANDLE process, u64 address, u16 bytes);

struct RemotePebs {
    u64 native = 0;   // address of the 64-bit PEB
    u64 wow64 = 0;    // address of the 32-bit PEB of a WOW64 process, otherwise 0
};
bool queryPebs(HANDLE process, RemotePebs& pebs, InspectResult& r);

// ---------------------------------------------------------------- tokens and names
// These need advapi32: ask haveSecurityDll() first.
bool haveSecurityDll();
std::wstring accountName(PSID sid);   // DOMAIN\name, or the SID as text
bool tokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS cls, std::vector<u8>& buf);
template <class T>
bool tokenValue(HANDLE token, TOKEN_INFORMATION_CLASS cls, T& value) {
    DWORD len = 0;
    return GetTokenInformation(token, cls, &value, sizeof(T), &len) != 0;
}

// Text in a fixed-size array that somebody else filled in, whether or not it is terminated.
template <size_t N>
std::wstring boundedText(const wchar_t (&text)[N]) {
    return std::wstring(text, wcsnlen(text, N));
}

// ---------------------------------------------------------------- system-wide lists
// Every process that runs now. `visit(const nt::SystemProcessInfo&, std::wstring_view imageName)`.
// False when the list could not be had, or not as a whole.
template <class F>
bool forEachProcess(F&& visit) {
    std::vector<u8> buf;
    size_t valid = 0;
    if (!nt::ok(nt::querySystemInfo(nt::SystemProcessInformation, buf, &valid))) return false;
    nt::ProcessWalk walk(buf.data(), valid, nt::SystemProcessInformation);
    while (const nt::SystemProcessInfo* p = walk.next())
        visit(*p, walk.imageName());
    return !walk.damaged();
}
inline u32 pidOf(const nt::SystemProcessInfo& p) {
    return (u32)(ULONG_PTR)p.UniqueProcessId;
}

// Every handle on the system. Tens of megabytes on a busy machine. The result points into `buf`.
const nt::SystemHandleInfoEx* systemHandles(std::vector<u8>& buf, size_t& count, InspectResult& r);

// The name of a named job object the process belongs to, "" when there is none or none that can be
// found. `who` identifies the process behind the handle.
std::wstring jobNameOf(HANDLE process, const ProcRef& who);

// ---------------------------------------------------------------- threads that may never return
// Starts a detached thread for work that can block inside the kernel for good. The thread shares
// the ownership of `state`, so nobody has to wait for it. False when Windows has no thread or
// memory to give: `body` has not run then and will not.
bool startDetachedThread(unsigned(__stdcall* entry)(void*), void* arg) noexcept;
void introduceThread(const wchar_t* name) noexcept;   // what a thread does first: its name, role and stack reserve

template <class State>
bool startDetached(const std::shared_ptr<State>& state, const wchar_t* name, void (*body)(State&)) noexcept {
    struct Start {
        std::shared_ptr<State> state;
        const wchar_t* name = nullptr;
        void (*body)(State&) = nullptr;
        static unsigned __stdcall run(void* arg) {
            const std::unique_ptr<Start> self(static_cast<Start*>(arg));
            introduceThread(self->name);
            self->body(*self->state);
            return 0;
        }
    };
    std::unique_ptr<Start> start(new (std::nothrow) Start);
    if (!start) return false;
    start->state = state;
    start->name = name;
    start->body = body;
    if (!startDetachedThread(&Start::run, start.get())) return false;
    start.release();   // the thread's from here on
    return true;
}

}   // namespace tw::procdetail
