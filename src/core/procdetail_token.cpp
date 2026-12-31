// The security token of another process.
#include "core/procdetail_internal.h"

namespace tw {
namespace {
using namespace procdetail;

TokenInfo::Group groupOf(PSID sid, DWORD attributes) {
    TokenInfo::Group group;
    group.sid = sidToString(sid);
    group.name = accountName(sid);
    group.attributes = attributes;
    group.flags = groupAttributesText(attributes);
    return group;
}

// Fills in what Windows gives; `known` says what that was.
void fillToken(HANDLE token, TokenInfo& out) {
    std::vector<u8> buf;
    if (const UserOfToken user(token); user.get()) {
        out.userSid = user.text();
        out.user = accountName(user.get());
    }

    TOKEN_ELEVATION elevation{};
    out.known.elevated = tokenValue(token, TokenElevation, elevation);
    out.elevated = elevation.TokenIsElevated != 0;
    TOKEN_ELEVATION_TYPE elevationType = TokenElevationTypeDefault;
    if (tokenValue(token, TokenElevationType, elevationType)) {
        out.elevation = elevationType == TokenElevationTypeFull      ? ElevationKind::Full
                        : elevationType == TokenElevationTypeLimited ? ElevationKind::Limited
                                                                     : ElevationKind::Default;
    }
    out.elevationType = elevationKindName(out.elevation);
    DWORD value = 0;
    if ((out.known.virtualized = tokenValue(token, TokenVirtualizationEnabled, value))) out.virtualized = value != 0;
    if ((out.known.sessionId = tokenValue(token, TokenSessionId, value))) out.sessionId = value;
    if ((out.known.appContainer = tokenValue(token, TokenIsAppContainer, value))) out.appContainer = value != 0;
    if (out.appContainer && tokenInformation(token, TokenAppContainerSid, buf)) {
        const PSID sid = reinterpret_cast<const TOKEN_APPCONTAINER_INFORMATION*>(buf.data())->TokenAppContainer;
        if (sid) out.appContainerSid = sidToString(sid);
    }

    bool integrityListed = false;
    if (tokenInformation(token, TokenGroups, buf)) {
        out.known.groups = true;
        const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(buf.data());
        out.groups.reserve((size_t)groups->GroupCount + 1);
        for (DWORD i = 0; i < groups->GroupCount; ++i) {
            const SID_AND_ATTRIBUTES& g = groups->Groups[i];
            out.groups.push_back(groupOf(g.Sid, g.Attributes));
            if ((g.Attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID) out.logonSid = out.groups.back().sid;
            if (g.Attributes & (SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED)) integrityListed = true;
        }
    }
    // TokenGroups leaves the integrity label out; list it like whoami /groups does.
    if (!integrityListed && tokenInformation(token, TokenIntegrityLevel, buf)) {
        const SID_AND_ATTRIBUTES& label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buf.data())->Label;
        if (label.Sid && IsValidSid(label.Sid))
            out.groups.push_back(groupOf(label.Sid, label.Attributes | SE_GROUP_INTEGRITY));
    }

    if (tokenInformation(token, TokenPrivileges, buf)) {
        out.known.privileges = true;
        const auto* privs = reinterpret_cast<const TOKEN_PRIVILEGES*>(buf.data());
        out.privileges.reserve(privs->PrivilegeCount);
        for (DWORD i = 0; i < privs->PrivilegeCount; ++i) {
            LUID luid = privs->Privileges[i].Luid;
            const DWORD attrs = privs->Privileges[i].Attributes;
            TokenInfo::Privilege priv;
            wchar_t text[256];
            DWORD n = _countof(text);
            if (LookupPrivilegeNameW(nullptr, &luid, text, &n))
                priv.name.assign(text, n);
            else
                priv.name = format(L"Privilege %u", luid.LowPart);
            DWORD language = 0;
            n = _countof(text);
            if (LookupPrivilegeDisplayNameW(nullptr, priv.name.c_str(), text, &n, &language))
                priv.description.assign(text, n);
            priv.enabled = (attrs & SE_PRIVILEGE_ENABLED) != 0;
            priv.enabledByDefault = (attrs & SE_PRIVILEGE_ENABLED_BY_DEFAULT) != 0;
            out.privileges.push_back(std::move(priv));
        }
        std::sort(
            out.privileges.begin(), out.privileges.end(),
            [](const TokenInfo::Privilege& a, const TokenInfo::Privilege& b) { return compareI(a.name, b.name) < 0; });
    }
}

}   // namespace

const wchar_t* elevationKindName(ElevationKind kind) {
    switch (kind) {
        case ElevationKind::Default: return L"Default";
        case ElevationKind::Full: return L"Full (elevated)";
        case ElevationKind::Limited: return L"Limited";
        case ElevationKind::Unknown: break;
    }
    return L"";
}

std::wstring groupAttributesText(u32 attributes) {
    std::wstring flags;
    const auto add = [&](const wchar_t* text) {
        if (!flags.empty()) flags += L", ";
        flags += text;
    };
    const bool integrity = (attributes & (SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED)) != 0;
    const bool denyOnly = (attributes & SE_GROUP_USE_FOR_DENY_ONLY) != 0;
    const bool enabled = (attributes & SE_GROUP_ENABLED) != 0;
    if (integrity) add(L"Integrity");
    if (attributes & SE_GROUP_MANDATORY) add(L"Mandatory");
    if (enabled)
        add(L"Enabled");
    else if (!integrity && !denyOnly)
        add(L"Disabled");
    // Only worth a mention when it disagrees with the current state.
    if (!integrity && !denyOnly && ((attributes & SE_GROUP_ENABLED_BY_DEFAULT) != 0) != enabled)
        add(enabled ? L"Disabled by default" : L"Enabled by default");
    if (attributes & SE_GROUP_OWNER) add(L"Owner");
    if (denyOnly) add(L"Deny only");
    if ((attributes & SE_GROUP_LOGON_ID) == SE_GROUP_LOGON_ID)
        add(L"Logon ID");
    else if (attributes & SE_GROUP_RESOURCE)
        add(L"Resource");
    return flags;
}

InspectResult readToken(const ProcRef& target, TokenInfo& out) {
    out = TokenInfo{};
    InspectResult r = guarded([&](InspectResult& result) {
        if (!haveSecurityDll())
            return fail(result, InspectFailure::NotAvailable,
                        L"The security library of Windows (advapi32.dll) is not available.");
        const Handle process = openInspected(target, PROCESS_QUERY_LIMITED_INFORMATION, 0, result);
        if (!process) return false;
        Handle token;
        if (!OpenProcessToken(process.get(), TOKEN_QUERY, token.put())) return failWin32(result, GetLastError());
        fillToken(token.get(), out);
        out.level = processIntegrity(process.get());
        out.integrity = integrityName(out.level);
        const TokenInfo::Known& known = out.known;
        if (out.userSid.empty() || out.level == Integrity::Unknown || out.elevation == ElevationKind::Unknown ||
            !known.sessionId || !known.elevated || !known.virtualized || !known.appContainer || !known.groups ||
            !known.privileges)
            result.incomplete = L"Windows did not give all of the token.";
        return true;
    });
    if (!r) out = TokenInfo{};
    return r;
}

}   // namespace tw
