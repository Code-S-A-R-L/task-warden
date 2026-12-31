// Windows services and drivers: listing them, and starting, stopping and configuring them.
//
// Everything here asks the service control manager, which answers when it likes (on a damaged system
// it may not answer at all): call it from a background thread, never from the UI thread. Functions
// that return a list may throw std::bad_alloc; those that change a service do not throw.
#pragma once

#include "core/common.h"

#include <winsvc.h>

namespace tw {

// ServiceInfo::startType when Windows does not say how the service starts.
inline constexpr u32 kStartTypeUnknown = 0xFFFFFFFF;

// What is marked (full) is filled in with ServiceDetail::Full only.
struct ServiceInfo {
    std::wstring name;   // service key name
    std::wstring displayName;
    std::wstring description;            // (full)
    std::wstring binaryPath;             // (full) ImagePath / lpBinaryPathName (as configured, may contain arguments)
    std::wstring account;                // (full) "LocalSystem", "NT AUTHORITY\LocalService", ...
    std::wstring group;                  // (full) svchost group (the -k argument) or load-order group; may be empty
    u32 pid = 0;                         // 0 when not running
    u32 state = 0;                       // SERVICE_STOPPED, SERVICE_RUNNING, ...; 0 when the service hides it
    u32 startType = kStartTypeUnknown;   // (full) SERVICE_BOOT_START .. SERVICE_DISABLED, or kStartTypeUnknown
    u32 type = 0;                        // SERVICE_WIN32_OWN_PROCESS, SERVICE_KERNEL_DRIVER, ...
    u32 controlsAccepted = 0;            // SERVICE_ACCEPT_STOP, SERVICE_ACCEPT_PAUSE_CONTINUE, ...
    bool delayedStart = false;           // (full) Automatic (Delayed Start)
    bool triggerStart = false;           // (full) has service triggers
    bool isDriver = false;

    bool startTypeKnown() const { return startType != kStartTypeUnknown; }
};

// ---------------------------------------------------------------- listing
enum class ServiceKinds : u8 { Services, Drivers, Both };
enum class ServiceDetail : u8 {
    Basic,   // name, displayName, pid, state, type, controlsAccepted: quick
    Full,    // the configuration as well
};

struct ServiceList {
    std::vector<ServiceInfo> items;
    u32 error = 0;          // the Win32 error that kept the list from being complete; 0 when it is
    std::wstring message;   // the same as a sentence for the user; empty when the list is complete
};

// Lists services, and remembers their configuration from one listing to the next (asking for it is
// the slow part). An entry is asked for again when the service's registry key has changed, or one of
// the keys below it that matter here, and in any case after one to two minutes. Safe to use from
// several threads at once.
class ServiceSource;   // core/services_source.h
class ServiceCatalog {
public:
    ServiceCatalog();                                                 // of this computer
    explicit ServiceCatalog(std::shared_ptr<ServiceSource> source);   // for a test: of services it has made up
    ~ServiceCatalog();
    ServiceCatalog(const ServiceCatalog&) = delete;
    ServiceCatalog& operator=(const ServiceCatalog&) = delete;

    ServiceList list(ServiceKinds kinds, ServiceDetail detail);
    void clear();          // forgets everything that was remembered
    size_t remembered();   // how many entries that would be

private:
    struct Impl;
    struct OfThisComputer;
    std::unique_ptr<Impl> impl_;
};

// The same with one catalog for the whole program.
ServiceList listServices(ServiceKinds kinds, ServiceDetail detail);
// The same without a word about errors: the services and, with `includeDrivers`, the drivers too.
std::vector<ServiceInfo> enumServices(bool includeDrivers, bool withDetails);

// The service manager's own list, entry by entry, for whoever needs a part of it only and often: `types`
// (SERVICE_WIN32, SERVICE_DRIVER) and `states` (SERVICE_ACTIVE, SERVICE_STATE_ALL) say which, `each` is
// called with every one. `manager` is opened with SC_MANAGER_ENUMERATE_SERVICE (advapi32.dll is known to be
// there, then). `buffer` holds the entries while the call lasts. It is used at the size it has (an empty one
// is given a usual size), so a caller that asks again and again keeps one that takes the whole list at once.
// Returns the Win32 error that ended the list early; `each` has seen what came before.
u32 forEachService(SC_HANDLE manager, u32 types, u32 states, std::vector<u8>& buffer,
                   const std::function<void(const ENUM_SERVICE_STATUS_PROCESSW&)>& each);

const wchar_t* serviceStateName(u32 state);   // "Running", "Stopped", ...
// "Automatic (Delayed, Trigger)"; empty when unknown
std::wstring serviceStartTypeName(u32 startType, bool delayed, bool trigger);
// "Own process", "Shared process", "Kernel driver", ...
std::wstring serviceTypeName(u32 type);

// ---------------------------------------------------------------- control
enum class ServiceCommand : u8 { Start, Stop, Restart, Pause, Continue };

// How a command to a service ended.
struct ServiceResult {
    enum class Kind : u8 {
        Ok,
        Refused,      // this program does not do it: Windows needs the service (see serviceRefusal)
        NoManager,    // Windows' service manager could not be reached
        Failed,       // Windows or the service said no: see `error`
        TimedOut,     // asked for, but not done by the end of the waiting time; it may still happen
        GaveUp,       // the service ended instead of reaching the state it was asked for
        Incomplete,   // done to the service itself, but not to everything that belongs to it: see `message`
    };
    Kind kind = Kind::Ok;
    u32 error = 0;   // the Win32 error behind it; 0 when there is none
    // a sentence for the user (Windows' own errors in the language of Windows); empty on success
    std::wstring message;
    // Stop: the services taken down along with it (without the service itself)
    std::vector<std::wstring> stopped;
    // services that ran before the command, were stopped for it, and are not running again
    std::vector<std::wstring> stillStopped;

    bool ok() const { return kind == Kind::Ok; }
    // Windows refused it for want of rights. (Not: the service itself gave up over a file it may not open.)
    bool accessDenied() const {
        return error == ERROR_ACCESS_DENIED && (kind == Kind::Failed || kind == Kind::NoManager);
    }
};

// Gives a service a command and waits until it has taken effect: at most `timeoutMs` for the service
// and as long again for each service that depends on it (0: as long as is usual for the command).
// Stop and Restart first stop the running services that depend on it, and Restart starts them again
// afterwards. When either fails half way, everything that was stopped is started again as far as
// Windows allows; every one of them is tried, and those that stay down are named. A service Windows
// does not work without is not stopped, paused or restarted, and neither is one it depends on.
[[nodiscard]] ServiceResult serviceControl(const std::wstring& name, ServiceCommand command, u32 timeoutMs = 0);

// Sets how a service starts: SERVICE_AUTO_START (`delayed`: some time after Windows has started),
// SERVICE_DEMAND_START or SERVICE_DISABLED. When only one half of the change succeeds, that half is
// taken back. A service Windows does not work without is not disabled, and a driver that is loaded
// while Windows starts (SERVICE_BOOT_START, SERVICE_SYSTEM_START) keeps its start type.
[[nodiscard]] ServiceResult serviceChangeStartType(const std::wstring& name, u32 startType, bool delayed);

// The running services that depend on this one, in the order in which stopping it would stop them:
// for asking first. `error`: the Win32 error when they could not all be determined.
std::vector<std::wstring> serviceActiveDependents(const std::wstring& name, u32* error = nullptr);

// Why this program does not stop or disable a service: a sentence for the user. Empty for a service
// Windows works without.
std::wstring serviceRefusal(const std::wstring& name);

// The same commands with nothing but the message: empty on success.
[[nodiscard]] std::wstring serviceStart(const std::wstring& name, u32 timeoutMs = 0);
[[nodiscard]] std::wstring serviceStop(const std::wstring& name, u32 timeoutMs = 0);
[[nodiscard]] std::wstring serviceRestart(const std::wstring& name, u32 timeoutMs = 0);
[[nodiscard]] std::wstring servicePause(const std::wstring& name, u32 timeoutMs = 0);
[[nodiscard]] std::wstring serviceContinue(const std::wstring& name, u32 timeoutMs = 0);
[[nodiscard]] std::wstring serviceSetStartType(const std::wstring& name, u32 startType, bool delayed);

}   // namespace tw
