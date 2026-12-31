// What started a process, worked out from what is recorded about it and its parent and from the
// services, tasks and startup entries of the machine. A function of what it is given: nothing here
// asks Windows.
#pragma once

#include "core/history_record.h"
#include "core/startup.h"

namespace tw {

// What the origin of a process is worked out from. Every part is optional.
struct OriginFacts {
    const ProcRecord* parent = nullptr;   // the record of its parent
    // The services running in a process, as the service manager lists them (never read off a command line):
    const std::vector<std::wstring>* ownServices = nullptr;      // in the process itself
    const std::vector<std::wstring>* parentServices = nullptr;   // in its parent (or what hostedService says of that)
    // in the process that created it, when that is not the parent
    const std::vector<std::wstring>* creatorServices = nullptr;
    const std::vector<StartupItem>* startup = nullptr;   // the startup entries
    const std::vector<StartupItem>* tasks = nullptr;     // every scheduled task that runs a program
    // the name registered for the comAppId of its command line
    std::wstring comClass;
};
// Names what really started a process: the service, task, startup entry or broker behind the parent
// Windows recorded, and says so when the recorded parent is not the process that created it.
ProcOrigin describeOrigin(const ProcRecord& r, const OriginFacts& facts);

namespace hist {

// The parts of Windows that start programs on behalf of something else.
enum class Broker { None, ServiceManager, TaskScheduler, Wmi, ComLauncher, Elevation, Shell, SignIn };
// Which of them a process is. Any program can call itself services.exe: only the one at the place
// where Windows keeps it counts, running the way Windows runs it.
Broker brokerOf(const ProcRecord& process, const std::vector<std::wstring>* services);

// The service that a service host ("svchost.exe -k <group> -s <service>") was started for, from its
// command line. Empty when `process` is not a service host that the service manager (`parent`) started.
std::wstring hostedService(const ProcRecord& process, const ProcRecord* parent);

// The application id of "dllhost.exe /Processid:{...}", or nothing when it is not a well-formed one.
std::wstring comAppId(const std::wstring& commandLine);

// Of the entries that run the program of `r` (tasks, or else startup entries), the one whose
// arguments fit its command line best. `candidates`: how many run that program at all.
const StartupItem* closestItem(const std::vector<StartupItem>* items, const ProcRecord& r, bool tasks, u32& candidates);
OriginEntry entryOf(const StartupItem& item);

// The program a command line starts, when it names one by a full path. Not every command line can be
// told apart into program and arguments: then nothing is returned.
std::wstring programFromCommandLine(const std::wstring& commandLine);

}   // namespace hist
}   // namespace tw
