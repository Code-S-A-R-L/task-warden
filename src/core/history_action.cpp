#include "core/history_action.h"

#include "core/history_origin.h"

namespace tw {

namespace {

// A service's configured command line with the Windows folder filled in: from Windows, not from
// the environment, which belongs to whoever started this program.
std::wstring serviceCommand(const std::wstring& configured) {
    const std::wstring s = trim(configured);
    for (const wchar_t* spelled : {L"%SystemRoot%\\", L"%windir%\\", L"\\SystemRoot\\"})
        if (startsWithI(s, spelled)) return windowsDir() + L"\\" + s.substr(wcslen(spelled));
    return startsWithI(s, L"System32\\") ? windowsDir() + L"\\" + s : s;
}

// Does the command line begin with this program?
bool runsProgram(std::wstring_view command, const std::wstring& path) {
    if (!command.empty() && command[0] == L'"')
        return !path.empty() && startsWithI(command.substr(1), path) &&
               command.substr(1 + path.size()).starts_with(L'"');
    return !path.empty() && startsWithI(command, path) &&
           (command.size() == path.size() || command[path.size()] == L' ' || command[path.size()] == L'\t');
}

// Is `r` a process of this service, going by what the service manager says now?
bool startedForService(const ServiceInfo& s, const ProcRecord& r, bool stillRunning) {
    if (stillRunning && s.pid && s.pid == r.pid) return true;
    const std::wstring configured = serviceCommand(s.binaryPath), actual = trim(r.commandLine);
    if (configured.empty() || !runsProgram(configured, r.path)) return false;
    // (To a shared host that gets a process of its own for one service, the service manager adds which.)
    return equalsI(actual, configured) || equalsI(actual, configured + L" -s " + s.name);
}

EntryDecision refuse(EntryVerdict why, std::wstring message) {
    EntryDecision d;
    d.verdict = why;
    d.message = std::move(message);
    return d;
}

}   // namespace

std::wstring originEntryText(const ProcOrigin& o) {
    const OriginEntry& e = o.target;
    switch (e.kind) {
        case OriginEntry::Kind::Service: return L"the service " + e.name;
        case OriginEntry::Kind::Task:
            return L"the scheduled task " + (e.where == L"\\" ? e.where : e.where + L"\\") + e.name;
        case OriginEntry::Kind::Startup: return L"the startup entry " + e.name + L" (" + e.where + L")";
        default: return {};
    }
}

std::wstring originEntryRefusal(const ProcOrigin& o) {
    return o.target.kind == OriginEntry::Kind::Service ? serviceRefusal(o.target.name) : std::wstring();
}

EntryDecision decideDisable(const ProcRecord& r, const RegisteredEntries& now) {
    const OriginEntry& wanted = r.origin.target;
    if (wanted.empty() || !wellFormed(wanted))
        return refuse(EntryVerdict::NoEntry, L"What starts it is not an entry that can be switched off.");
    if (std::wstring refusal = originEntryRefusal(r.origin); !refusal.empty())
        return refuse(EntryVerdict::NeededByWindows, std::move(refusal));
    const std::wstring entry = originEntryText(r.origin);
    const auto gone = [&] {
        return refuse(EntryVerdict::Gone,
                      L"Windows does not list " + entry + L" any more: there is nothing to switch off.");
    };
    const auto unconfirmed = [&] {
        return refuse(EntryVerdict::NotConfirmed, L"Windows' present settings do not show that " + entry + L" starts " +
                                                      (r.name.empty() ? std::wstring(L"this program") : r.name) +
                                                      L", so it is left as it is.");
    };
    // A path that was only read off the command line is no evidence.
    if (r.path.empty() || r.pathGuessed) return unconfirmed();

    EntryDecision d;
    if (wanted.kind == OriginEntry::Kind::Service) {
        for (const ServiceInfo& s : now.services) {
            if (!equalsI(s.name, wanted.name)) continue;
            if (!startedForService(s, r, now.stillRunning)) return unconfirmed();
            d.verdict = EntryVerdict::Allowed;
            d.service = &s;
            return d;
        }
        return gone();
    }
    const bool isTask = wanted.kind == OriginEntry::Kind::Task;
    const std::vector<StartupItem>& items = isTask ? now.tasks : now.startup;
    const bool there =
        std::any_of(items.begin(), items.end(), [&](const StartupItem& it) { return hist::entryOf(it) == wanted; });
    if (!there) return gone();
    u32 candidates = 0;
    const StartupItem* found = hist::closestItem(&items, r, isTask, candidates);
    if (!found || !(hist::entryOf(*found) == wanted)) return unconfirmed();
    if (!found->canToggle)
        return refuse(EntryVerdict::NotSwitchable, L"Windows offers no way to switch this kind of startup entry off.");
    d.verdict = EntryVerdict::Allowed;
    d.item = found;
    return d;
}

EntryOutcome disableOriginEntry(const ProcRecord& r) {
    RegisteredEntries now;
    switch (r.origin.target.kind) {
        case OriginEntry::Kind::Service: {
            ServiceList all = listServices(ServiceKinds::Services, ServiceDetail::Full);
            if (all.items.empty())
                return EntryOutcome{
                    all.error == ERROR_ACCESS_DENIED ? EntryVerdict::AccessDenied : EntryVerdict::Failed, all.message};
            now.services = std::move(all.items);
            const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r.pid));
            FILETIME created{}, exited{}, kernel{}, user{};
            DWORD code = 0;
            now.stillRunning = process && GetProcessTimes(process.get(), &created, &exited, &kernel, &user) &&
                               r.startedAt(fileTimeToU64(created)) && GetExitCodeProcess(process.get(), &code) &&
                               code == STILL_ACTIVE;
            break;
        }
        case OriginEntry::Kind::Task: now.tasks = enumAllScheduledTasks(); break;
        case OriginEntry::Kind::Startup: now.startup = enumStartupItems(); break;
        default: break;
    }
    const EntryDecision d = decideDisable(r, now);
    if (d.verdict != EntryVerdict::Allowed) return EntryOutcome{d.verdict, d.message};
    if (d.service) {
        const ServiceResult done = serviceChangeStartType(d.service->name, SERVICE_DISABLED, false);
        if (done.ok()) return EntryOutcome{EntryVerdict::Allowed, {}};
        const bool needed = done.kind == ServiceResult::Kind::Refused;
        return EntryOutcome{done.accessDenied() ? EntryVerdict::AccessDenied
                            : needed            ? EntryVerdict::NeededByWindows
                                                : EntryVerdict::Failed,
                            done.message};
    }
    const std::wstring problem = setStartupEnabled(*d.item, false);
    if (problem.empty()) return EntryOutcome{EntryVerdict::Allowed, {}};
    // (Its message is in the language Windows is set to: the text to look for comes from Windows as well.)
    return EntryOutcome{containsI(problem, errorMessage(ERROR_ACCESS_DENIED)) ? EntryVerdict::AccessDenied
                                                                              : EntryVerdict::Failed,
                        problem};
}

}   // namespace tw
