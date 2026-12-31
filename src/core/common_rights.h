// What this process is allowed to do, and accounts by their security identifier.
#pragma once

#include <span>
#include <string>
#include <utility>

#include "core/common_types.h"

namespace tw {

// Whether this process runs with administrator rights. When Windows will not say, the answer is
// yes: what asks this question grants something to a copy without those rights (folders named by the
// environment, for one), so a wrong yes costs a feature and a wrong no would open a door. Needs the
// kernel only.
bool isElevated();

bool enablePrivilege(const wchar_t* name);   // e.g. SE_DEBUG_NAME; false when this account does not hold it
// The privileges whose numbers this program knows without asking (see enablePrivilege). For a test
// that compares them with what Windows says.
std::span<const std::pair<const wchar_t*, DWORD>> knownPrivileges();

std::wstring sidToString(PSID sid);
// The account behind a SID. The first question about an account goes to the security authority,
// which may ask a domain controller: that can take many seconds, so never on the UI thread.
// False when nobody knows the account (now): `name` is then the SID as text, so that there is
// always something to show, and `domain` is empty. Answers are remembered, failures only briefly.
bool lookupSid(PSID sid, std::wstring& name, std::wstring& domain);

}   // namespace tw
