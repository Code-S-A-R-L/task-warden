// What the parts of the per-process inspection share: see procdetail_internal.h. The parts are
//   procdetail_modules.cpp      loaded modules
//   procdetail_handles.cpp      the handle scan, closing a handle in another process
//   procdetail_names.cpp        object names, and the watchdog around asking for them
//   procdetail_environment.cpp  environment block and current directory
//   procdetail_token.cpp        security token
//   procdetail_windows.cpp      windows
//   procdetail_traits.cpp       mitigations, priorities, DPI awareness
//   procdetail_jobs.cpp         the name of the job object a process is in
//   procdetail_locks.cpp        "what is locking this file?"
//   procdetail_waits.cpp        wait chains
#include "core/procdetail_internal.h"

#include "core/resilience.h"

#include <process.h>

namespace tw::procdetail {

namespace {
constexpr unsigned kSmallStackBytes = 256 * 1024;   // reserved, not used up: threads that only wait in the kernel

InspectFailure failureOf(DWORD error) {
    switch (error) {
        case ERROR_ACCESS_DENIED:
        case ERROR_PRIVILEGE_NOT_HELD: return InspectFailure::AccessDenied;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
        case ERROR_NO_SYSTEM_RESOURCES:
        case ERROR_COMMITMENT_LIMIT: return InspectFailure::OutOfMemory;
        case ERROR_MOD_NOT_FOUND:
        case ERROR_PROC_NOT_FOUND:
        case ERROR_NOT_SUPPORTED: return InspectFailure::NotAvailable;
        default: return InspectFailure::Other;
    }
}
}   // namespace

// ================================================================ results
bool fail(InspectResult& r, InspectFailure why, std::wstring message, u32 systemError) {
    r.failure = why;
    r.systemError = systemError;
    r.message = std::move(message);
    r.incomplete.clear();
    return false;
}

bool failWin32(InspectResult& r, DWORD error) {
    return fail(r, failureOf(error), errorMessage(error), error);
}

bool failStatus(InspectResult& r, NTSTATUS status) {
    const DWORD error = nt::RtlNtStatusToDosError(status);
    return fail(r, failureOf(error), ntStatusMessage(status), error);
}

bool failExited(InspectResult& r) {
    return fail(r, InspectFailure::Exited, L"The process has exited.");
}

// ================================================================ the inspected process
Handle openInspected(const ProcRef& target, DWORD access, DWORD fallbackAccess, InspectResult& r) {
    if (target.pid == kPidIdle) {
        fail(r, InspectFailure::NotAvailable, L"The System Idle Process cannot be inspected.");
        return {};
    }
    Handle h(OpenProcess(access, FALSE, target.pid));
    DWORD error = h ? ERROR_SUCCESS : GetLastError();
    if (!h && fallbackAccess && error == ERROR_ACCESS_DENIED) {
        h.reset(OpenProcess(fallbackAccess, FALSE, target.pid));
        if (!h) error = GetLastError();
    }
    if (!h) {
        if (error == ERROR_INVALID_PARAMETER)
            fail(r, InspectFailure::Exited, L"The process does not exist (it may have exited).", error);
        else
            failWin32(r, error);
        return {};
    }
    // Held from here on, so its number cannot change hands: is it the process that was listed?
    if (!isSameProcess(h.get(), target)) {
        failExited(r);
        return {};
    }
    return h;
}

bool hasExited(HANDLE process) {
    DWORD code = 0;
    if (!GetExitCodeProcess(process, &code)) return false;
    if (code != STILL_ACTIVE) return true;
    // A program may end with this very number (259) as its exit code. Only the process object
    // itself tells for certain, to a handle that may wait for it. (The id is the same process's
    // for as long as `process` is held.)
    const Handle wait(OpenProcess(SYNCHRONIZE, FALSE, GetProcessId(process)));
    return wait && WaitForSingleObject(wait.get(), 0) == WAIT_OBJECT_0;
}

std::wstring processImageName(HANDLE process) {
    return process ? baseName(processImagePath(process)) : std::wstring();
}

std::wstring processImageName(u32 pid) {
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    return processImageName(process.get());
}

size_t readRemotePartial(HANDLE process, u64 address, void* buffer, size_t size) {
    constexpr u64 kPageBytes = 0x1000;
    if (!address) return 0;
    SIZE_T got = 0;
    if (ReadProcessMemory(process, (LPCVOID)address, buffer, size, &got)) return std::min<size_t>(got, size);
    size_t total = 0;
    while (total < size) {
        const size_t chunk =
            std::min<size_t>(size - total, (size_t)(kPageBytes - ((address + total) & (kPageBytes - 1))));
        got = 0;
        if (!ReadProcessMemory(process, (LPCVOID)(address + total), (u8*)buffer + total, chunk, &got)) break;
        total += std::min<size_t>(got, chunk);
        if (got != chunk) break;
    }
    return total;
}

std::wstring readRemoteString(HANDLE process, u64 address, u16 bytes) {
    std::wstring s(bytes / sizeof(wchar_t), L'\0');
    if (!address || s.empty()) return {};
    const size_t got = readRemotePartial(process, address, s.data(), s.size() * sizeof(wchar_t));
    s.resize(wcsnlen(s.data(), got / sizeof(wchar_t)));
    return s;
}

bool queryPebs(HANDLE process, RemotePebs& pebs, InspectResult& r) {
    nt::ProcessBasicInfo pbi{};
    const NTSTATUS st = nt::NtQueryInformationProcess(process, nt::ProcessBasicInformation, &pbi, sizeof(pbi), nullptr);
    if (!nt::ok(st)) return failStatus(r, st);
    if (!pbi.PebBaseAddress) {
        if (hasExited(process)) return failExited(r);
        return fail(r, InspectFailure::NotAvailable,
                    L"The process has no user-mode address space to inspect (system or minimal process).");
    }
    pebs.native = (u64)pbi.PebBaseAddress;
    ULONG_PTR peb32 = 0;
    if (nt::ok(nt::NtQueryInformationProcess(process, nt::ProcessWow64Information, &peb32, sizeof(peb32), nullptr)))
        pebs.wow64 = peb32;
    return true;
}

// ================================================================ tokens and names
bool haveSecurityDll() {
    return haveDll(L"advapi32.dll");
}

std::wstring accountName(PSID sid) {
    std::wstring name, domain;
    if (!lookupSid(sid, name, domain)) return sidToString(sid);
    return domain.empty() ? name : domain + L"\\" + name;
}

bool tokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS cls, std::vector<u8>& buf) {
    for (int attempt = 0; attempt < 4; ++attempt) {   // (a token can change between the two questions)
        DWORD len = 0;
        GetTokenInformation(token, cls, nullptr, 0, &len);
        if (!len) return false;
        buf.resize(len);
        if (GetTokenInformation(token, cls, buf.data(), len, &len)) return true;
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
    }
    return false;
}

// ================================================================ threads that may never return
bool startDetachedThread(unsigned(__stdcall* entry)(void*), void* arg) noexcept {
    const uintptr_t thread =
        _beginthreadex(nullptr, kSmallStackBytes, entry, arg, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) return false;
    CloseHandle((HANDLE)thread);
    return true;
}

void introduceThread(const wchar_t* name) noexcept {
    SetThreadDescription(GetCurrentThread(), name);
    setThreadRole(ThreadRole::Background);
    guardThreadStack();
}

}   // namespace tw::procdetail
