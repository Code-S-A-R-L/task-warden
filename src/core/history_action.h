// "Disable what starts it": the one part of the process history that changes the system. Everything
// else (core/history.h and what it includes) only looks and remembers.
#pragma once

#include "core/history_record.h"
#include "core/services.h"
#include "core/startup.h"

namespace tw {

// "the service Spooler", "the scheduled task \Vendor\Check", "the startup entry Chat (HKCU\...\Run)":
// what switching the origin's entry off would act on. Empty when the origin names no such entry.
std::wstring originEntryText(const ProcOrigin& o);
// Why that entry is left alone, when it is one Windows cannot run without. Empty: it may be switched off.
std::wstring originEntryRefusal(const ProcOrigin& o);

enum class EntryVerdict : u8 {
    Allowed,           // nothing speaks against it / it is done
    NoEntry,           // what started the process is not an entry that could be switched off
    NeededByWindows,   // Windows does not work without it
    Gone,              // it is no longer registered
    NotConfirmed,      // it is registered, but nothing shows that it starts this program
    NotSwitchable,     // Windows has no way to switch this kind of entry off
    AccessDenied,      // it takes administrator rights
    Failed             // Windows refused for another reason
};
// What is registered with Windows at this moment.
struct RegisteredEntries {
    std::vector<ServiceInfo> services;   // with their configuration
    std::vector<StartupItem> startup, tasks;
    bool stillRunning = false;   // the recorded process itself still runs (so its id means it, and nobody else)
};
struct EntryDecision {
    EntryVerdict verdict = EntryVerdict::NoEntry;
    std::wstring message;                   // for a person; empty when allowed
    const ServiceInfo* service = nullptr;   // what to switch off, one of `now`: a service ...
    const StartupItem* item = nullptr;      // ... or a task or startup entry
};
// Decides what "disable what starts it" would switch off for the process `r`. The origin is worked
// out again from what is registered: a record can be old, and its file may have been written by
// anybody. Only an entry that is there and starts this very program is allowed. Changes nothing.
EntryDecision decideDisable(const ProcRecord& r, const RegisteredEntries& now);

struct EntryOutcome {
    EntryVerdict verdict = EntryVerdict::NoEntry;   // Allowed: it is switched off
    std::wstring message;                           // what went wrong; empty when it is switched off
};
// Switches off the entry that started the process `r`, so that it starts nothing again, if
// decideDisable allows it: a service is set to Disabled (it is not stopped), a scheduled task or
// startup entry is disabled the way Task Manager does it. Nothing is deleted; the Services and
// Startup pages turn it back on. Asks the service manager and the Task Scheduler: not on the UI thread.
EntryOutcome disableOriginEntry(const ProcRecord& r);

}   // namespace tw
