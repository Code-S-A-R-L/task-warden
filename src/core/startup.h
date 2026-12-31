// Programs that start by themselves: what is registered where, and switching an entry off and on.
//
// Covered: the Run and RunOnce keys of the user and of the machine (the 32-bit ones too),
// RunOnceEx, the Run lists that a policy sets, the two Startup folders, the start-up tasks of
// packaged apps, and every scheduled task, hidden or not, that a system start or a sign-in triggers.
// Not covered: services and drivers (they have a page of their own), and the ways into a process
// that starts anyway: Winlogon's Shell and Userinit, Active Setup, shell extensions, AppInit DLLs.
//
// "The user" is the one at the screen: when this program was given administrator rights with
// another account's password, the entries of whoever is signed in are the ones that matter.
//
// The keys, the Startup folders and the folder of the Task Scheduler that are looked through are those
// that core/machine.h names. What lies outside them is not listed, and cannot be switched.
#pragma once

#include "core/common.h"
#include "core/common_firmware.h"   // lastBiosTimeMs, for the callers that look for it here

namespace tw {

enum class StartupSource : u8 { RegistryRun, RegistryRunOnce, StartupFolder, ScheduledTask, PackagedApp };

// Which entry an item is. Made here and nowhere else, so that what setStartupEnabled acts on is
// always something that was found; two items are the same entry when their ids are equal.
class StartupItemId {
public:
    bool empty() const { return name_.empty(); }
    bool operator==(const StartupItemId&) const = default;

private:
    friend struct StartupItemIdAccess;   // core/startup.cpp
    StartupSource source_ = StartupSource::RegistryRun;
    bool machine_ = false;   // under HKLM, or in the Startup folder of all users
    std::wstring owner_;     // whose hive it is in, as a SID, when it is not this process's user's
    std::wstring place_;     // registry key | folder | task folder
    std::wstring name_;      // value | file | task
};

struct StartupItem {
    using Source = StartupSource;

    std::wstring name;        // value name, shortcut name (without .lnk) or task name
    std::wstring command;     // full command line as configured
    std::wstring imagePath;   // resolved executable path (best effort; may be empty)
    std::wstring location;    // for reading: "HKCU\...\Run", "Startup folder (all users)", "Task Scheduler: \Path"
    Source source = Source::RegistryRun;
    bool enabled = true;
    bool canToggle = true;         // false when Windows offers no switch for it
    bool needsElevation = false;   // there is a switch, but this copy of the program has not got the rights to use it
    bool allUsers = false;         // starts for everybody who signs in, or with Windows itself; else for one account
    std::wstring account;          // that account, when it is not the one this program runs as
    bool wow64 = false;            // from the WOW6432Node view
    bool partOfWindows = false;    // a scheduled task that demonstrably is Windows' own

    // Where it is configured, for showing and for comparing with other sources. (What identifies
    // the entry is `id`.)
    std::wstring keyPath;     // registry key path (without root) | folder path | task folder path
    std::wstring valueName;   // registry value name | file name | task name
    StartupItemId id;
};

// The entries described at the top, without the scheduled tasks that are Windows' own (there are
// dozens, and no program among them). A task counts as Windows' own only on evidence: it is
// registered under \Microsoft\Windows, and everything it runs is a file in the Windows folder
// signed by Microsoft Windows that does one thing - not a program like cmd or rundll32 that runs
// what it is told to. Any other task in that folder, a favourite hiding place, is listed.
//
// Slow (COM, the disk, signatures the first time): not for the UI thread.
std::vector<StartupItem> enumStartupItems();
// The same with Windows' own tasks, marked partOfWindows.
std::vector<StartupItem> enumStartupItemsAndWindowsTasks();

// Every scheduled task that runs a program, whatever triggers it. For naming the task behind a
// process the Task Scheduler started.
std::vector<StartupItem> enumAllScheduledTasks();

// Enables or disables an entry the same way Task Manager does (a StartupApproved value for registry
// and folder entries, the task's own switch for tasks), so the result is honoured by Windows and
// visible in Task Manager. An entry that has gone in the meantime is left alone: a switch without
// an entry would silently apply to the next program that uses the name. Returns an empty string on
// success, else what stood in the way.
std::wstring setStartupEnabled(const StartupItemId& id, bool enabled);
inline std::wstring setStartupEnabled(const StartupItem& item, bool enabled) {
    return setStartupEnabled(item.id, enabled);
}

}   // namespace tw
