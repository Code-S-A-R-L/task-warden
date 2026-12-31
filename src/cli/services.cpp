// tw services and startup: what Windows starts by itself.
#include "core/services.h"

#include "cli/cli.h"
#include "core/startup.h"

namespace tw::cli {

Exit cmdServices(const Args& a) {
    const std::wstring filter = a.pos.empty() ? std::wstring() : a.pos[0];
    ServiceList list =
        listServices(a.has(L"drivers") ? ServiceKinds::Both : ServiceKinds::Services, ServiceDetail::Full);
    if (list.error && list.items.empty()) {
        err(L"the services could not be listed: " + list.message);
        return Exit::Failed;
    }
    std::sort(list.items.begin(), list.items.end(),
              [](const ServiceInfo& x, const ServiceInfo& y) { return compareI(x.name, y.name) < 0; });
    const Table table(
        {{L"NAME", 34}, {L"STATUS", 10}, {L"STARTUP", 22}, {L"PID", 8, true}, {L"DISPLAY NAME", 0, false, 2}});
    out(bold(table.header()) + L"\n");
    for (const ServiceInfo& s : list.items) {
        if (a.has(L"running") && s.state != SERVICE_RUNNING) continue;
        if (!filter.empty() && !containsI(s.name, filter) && !containsI(s.displayName, filter) &&
            !containsI(s.description, filter))
            continue;
        out(table.row({s.name, serviceStateName(s.state),
                       serviceStartTypeName(s.startType, s.delayedStart, s.triggerStart),
                       s.pid ? format(L"%u", s.pid) : std::wstring(), s.displayName}) +
            L"\n");
    }
    if (!list.error) return Exit::Ok;
    err(L"this is not every service: " + list.message);
    return Exit::Failed;
}

Exit cmdStartup(const Args& a) {
    // Whose entry it is: everybody's, the user's, or that of the account named (when this runs as
    // another one than the person at the screen).
    constexpr int kAccountWidth = 22;
    const Table table({{L"NAME", 36}, {L"STATE", 9, false, 1}, {L"SCOPE", kAccountWidth}, {L"COMMAND", 0, false, 1}});
    out(bold(table.header()) + L"\n");
    const std::vector<StartupItem> items = enumStartupItemsAndWindowsTasks();
    size_t leftOut = 0;
    for (const StartupItem& i : items) {
        if (i.partOfWindows && !a.has(L"all")) {
            ++leftOut;
            continue;
        }
        const std::wstring scope = i.allUsers ? L"all users" : i.account.empty() ? L"user" : i.account;
        out(table.row({i.name, i.enabled ? L"enabled" : L"disabled", scope, i.command}) + L"\n");
        std::wstring where = i.location;
        // (cut off above)
        if (cells(i.account) > kAccountWidth && !containsI(where, i.account)) where += L"  (" + i.account + L")";
        out(dim(std::wstring((size_t)table.fixedWidth(), L' ') + safe(where)) + L"\n");
    }
    if (leftOut)
        out(L"\n" +
            dim(format(L"Scheduled tasks of Windows itself that are not listed: %zu (--all lists them too)", leftOut)) +
            L"\n");
    if (const u32 ms = lastBiosTimeMs()) out(L"\nLast BIOS time: " + fmtNumber(ms / 1000.0, 1) + L" s\n");
    return Exit::Ok;
}

}   // namespace tw::cli
