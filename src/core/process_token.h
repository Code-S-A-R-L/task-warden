// Who a process runs as and how far Windows trusts it: the few facts this program reads from access
// tokens, and the one privilege it switches on for itself. Everything here is a direct question to
// the kernel; nothing asks a service (turning a SID into an account name does: see core/process_lookups.h).
#pragma once

#include "core/common.h"

namespace tw {

enum class Integrity : u8 { Unknown, Untrusted, Low, Medium, MediumPlus, High, System, Protected };
const wchar_t* integrityName(Integrity i);

// The user a token stands for. Holds the SID itself: get() stays valid as long as the object does.
class UserOfToken {
public:
    explicit UserOfToken(HANDLE token);
    UserOfToken(const UserOfToken&) = delete;   // (the SID points into the object)
    UserOfToken& operator=(const UserOfToken&) = delete;
    PSID get() const { return sid_; }   // null when the token would not say
    std::wstring text() const { return sidToString(sid_); }

private:
    alignas(TOKEN_USER) BYTE buf_[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    PSID sid_ = nullptr;
};

// The integrity level of a token opened with TOKEN_QUERY; Unknown when it has none or cannot be read.
// `rid` receives the exact number Windows compares.
Integrity tokenIntegrity(HANDLE token, DWORD* rid = nullptr);
// The same for a process opened with PROCESS_QUERY_LIMITED_INFORMATION.
Integrity processIntegrity(HANDLE process);

// The SID, as text, of the user a process opened with PROCESS_QUERY_LIMITED_INFORMATION runs as, and of the
// one this program runs as. "" when Windows will not say. (Both need advapi32.dll.)
std::wstring userSidOf(HANDLE process);
std::wstring ownUserSid();

// The debug privilege opens processes of other users and of Windows itself to inspection and to
// being ended. Only administrators have it, and Windows leaves it switched off until a program asks.
// This is the only place that asks. It is switched on for the whole process and stays on: the
// sampler needs it for every process that starts, for as long as the program runs. Programs call
// this once when they start; the sampler and the process actions call it again, which costs nothing
// once it is on, so that neither depends on having been told.
// Returns true only when this call switched it on, so that a caller that was refused something
// before knows whether asking again can give another answer.
bool acquireDebugPrivilege();

}   // namespace tw
