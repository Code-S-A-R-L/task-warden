#include "core/common.h"

#include <sddl.h>

#include "core/nt.h"

namespace tw {

namespace {

// The numbers of the privileges this program switches on, as the kernel's headers define them
// (SE_DEBUG_PRIVILEGE and so on in wdm.h; user-mode programs are only given the names). Knowing
// them saves a round trip to the security authority every time the program starts. A test compares
// the list with LookupPrivilegeValue.
constexpr std::pair<const wchar_t*, DWORD> kPrivilegeNumbers[] = {
    {SE_INCREASE_QUOTA_NAME, 5u},     {SE_SECURITY_NAME, 8u},        {SE_TAKE_OWNERSHIP_NAME, 9u},
    {SE_LOAD_DRIVER_NAME, 10u},       {SE_SYSTEM_PROFILE_NAME, 11u}, {SE_PROF_SINGLE_PROCESS_NAME, 13u},
    {SE_INC_BASE_PRIORITY_NAME, 14u}, {SE_BACKUP_NAME, 17u},         {SE_RESTORE_NAME, 18u},
    {SE_SHUTDOWN_NAME, 19u},          {SE_DEBUG_NAME, 20u},          {SE_INC_WORKING_SET_NAME, 33u},
};

}   // namespace

bool isElevated() {
    static std::atomic<int> known{-1};   // -1: not known yet
    if (const int answer = known.load(std::memory_order_relaxed); answer >= 0) return answer == 1;
    // Straight from the kernel: this has to be answered before anything is known about advapi32.
    Handle token;
    TOKEN_ELEVATION elevation{};
    ULONG got = 0;
    if (!nt::ok(nt::NtOpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) ||
        !nt::ok(nt::NtQueryInformationToken(token.get(), TokenElevation, &elevation, sizeof(elevation), &got)))
        return true;   // not remembered: the next question may be answered
    known.store(elevation.TokenIsElevated ? 1 : 0, std::memory_order_relaxed);
    return elevation.TokenIsElevated != 0;
}

std::span<const std::pair<const wchar_t*, DWORD>> knownPrivileges() {
    return kPrivilegeNumbers;
}

bool enablePrivilege(const wchar_t* name) {
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, token.put())) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    for (const auto& [text, number] : kPrivilegeNumbers)
        if (!_wcsicmp(text, name)) tp.Privileges[0].Luid.LowPart = number;
    if (!tp.Privileges[0].Luid.LowPart && !LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid)) return false;
    // Succeeds also when the token does not hold the privilege; only the last error tells.
    return AdjustTokenPrivileges(token.get(), FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
           GetLastError() == ERROR_SUCCESS;
}

std::wstring sidToString(PSID sid) {
    LPWSTR raw = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &raw)) return {};
    const std::unique_ptr<wchar_t, decltype(&LocalFree)> text(raw, LocalFree);
    return std::wstring(text.get());
}

bool lookupSid(PSID sid, std::wstring& name, std::wstring& domain) {
    // How long "nobody knows it" is believed. An account that has been deleted stays unknown; a
    // domain controller that could not be reached may answer next time.
    constexpr u64 kUnknownMs = 10 * 60'000, kUnreachableMs = 60'000;
    struct Answer {
        std::wstring name, domain;   // no name: a failure
        u64 until = 0;               // when a failure is forgotten
    };
    struct Cache {
        std::mutex mu;
        std::unordered_map<std::wstring, Answer> answers;
    };
    static Cache& cache = *new Cache;   // never destroyed: a lookup may outlast the main thread

    name.clear();
    domain.clear();
    if (!sid || !IsValidSid(sid)) return false;
    const std::wstring key = sidToString(sid);
    const u64 now = GetTickCount64();
    {
        std::lock_guard lk(cache.mu);
        const auto it = cache.answers.find(key);
        if (it != cache.answers.end() && (!it->second.name.empty() || now < it->second.until)) {
            const bool found = !it->second.name.empty();
            name = found ? it->second.name : key;
            domain = it->second.domain;
            return found;
        }
    }
    wchar_t n[256], d[256];
    DWORD nameChars = _countof(n), domainChars = _countof(d);
    SID_NAME_USE use;
    Answer answer;
    if (LookupAccountSidW(nullptr, sid, n, &nameChars, d, &domainChars, &use) && nameChars) {
        answer.name.assign(n, nameChars);
        answer.domain.assign(d, domainChars);
    } else {
        answer.until = GetTickCount64() + (GetLastError() == ERROR_NONE_MAPPED ? kUnknownMs : kUnreachableMs);
    }
    const bool found = !answer.name.empty();
    name = found ? answer.name : key;
    domain = answer.domain;
    std::lock_guard lk(cache.mu);
    cache.answers[key] = std::move(answer);
    return found;
}

}   // namespace tw
