#include "core/process_token.h"

namespace tw {

const wchar_t* integrityName(Integrity i) {
    switch (i) {
        case Integrity::Untrusted: return L"Untrusted";
        case Integrity::Low: return L"Low";
        case Integrity::Medium: return L"Medium";
        case Integrity::MediumPlus: return L"Medium+";
        case Integrity::High: return L"High";
        case Integrity::System: return L"System";
        case Integrity::Protected: return L"Protected";
        default: return L"";
    }
}

namespace {
Integrity integrityFromRid(DWORD rid) {
    if (rid < SECURITY_MANDATORY_LOW_RID) return Integrity::Untrusted;
    if (rid < SECURITY_MANDATORY_MEDIUM_RID) return Integrity::Low;
    if (rid < SECURITY_MANDATORY_MEDIUM_PLUS_RID) return Integrity::Medium;
    if (rid < SECURITY_MANDATORY_HIGH_RID) return Integrity::MediumPlus;
    if (rid < SECURITY_MANDATORY_SYSTEM_RID) return Integrity::High;
    if (rid < SECURITY_MANDATORY_PROTECTED_PROCESS_RID) return Integrity::System;
    return Integrity::Protected;
}
}   // namespace

UserOfToken::UserOfToken(HANDLE token) {
    DWORD len = 0;
    if (GetTokenInformation(token, TokenUser, buf_, sizeof(buf_), &len))
        sid_ = reinterpret_cast<const TOKEN_USER*>(buf_)->User.Sid;
}

Integrity tokenIntegrity(HANDLE token, DWORD* rid) {
    alignas(TOKEN_MANDATORY_LABEL) BYTE buf[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD len = 0;
    if (!GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &len)) return Integrity::Unknown;
    // A token can come without a label, and a label is a SID like any other: nothing is read through
    // it before it is known to be there and to have the part we want.
    const PSID label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
    if (!label || !IsValidSid(label)) return Integrity::Unknown;
    const DWORD parts = *GetSidSubAuthorityCount(label);
    if (!parts) return Integrity::Unknown;
    const DWORD level = *GetSidSubAuthority(label, parts - 1);
    if (rid) *rid = level;
    return integrityFromRid(level);
}

Integrity processIntegrity(HANDLE process) {
    Handle token;
    if (!process || !OpenProcessToken(process, TOKEN_QUERY, token.put())) return Integrity::Unknown;
    return tokenIntegrity(token.get());
}

std::wstring userSidOf(HANDLE process) {
    Handle token;
    if (!process || !OpenProcessToken(process, TOKEN_QUERY, token.put())) return {};
    return UserOfToken(token.get()).text();
}

std::wstring ownUserSid() {
    return userSidOf(GetCurrentProcess());
}

bool acquireDebugPrivilege() {
    static std::atomic<bool> on{false};
    if (on.load(std::memory_order_relaxed)) return false;
    if (!enablePrivilege(SE_DEBUG_NAME)) return false;
    return !on.exchange(true);
}

}   // namespace tw
