// Where a ServiceCatalog (core/services.h) gets its facts from: the service manager and the registry of
// this computer, or, in a test, a list of services that it has made up.
#pragma once

#include "core/services.h"

namespace tw {

// How a service or driver is configured.
struct ServiceConfig {
    std::wstring displayName;   // of a driver; that of a service comes with the list
    std::wstring description, binaryPath, account, group;
    u32 type = 0;                        // of a driver
    u32 startType = kStartTypeUnknown;   // unknown: nothing could be found out
    bool delayedStart = false, triggerStart = false;
};

// Tells whether a remembered configuration still is what the registry says. The time on a key changes
// with its own values and with the list of keys below it, but not with a value further down. So the
// one key below that matters is watched as well: TriggerInfo for a service (only whether there are
// any triggers is shown), StartOverride for a driver. What this cannot see (a text whose library has
// been replaced, another display language) is covered by the age limit.
struct ServiceStamp {
    u64 key = 0;     // Services\<name>; 0: cannot be read, never remembered
    u64 below = 0;   // the key below it; 0: there is none
    bool operator==(const ServiceStamp&) const = default;
};

// One look at the services, for one listing.
class ServiceLook {
public:
    virtual ~ServiceLook() = default;
    // The service manager's own list: what ServiceDetail::Basic has. `types`: SERVICE_WIN32, SERVICE_DRIVER.
    // Returns the Win32 error that ended it early; `out` has what came before.
    virtual u32 list(u32 types, std::vector<ServiceInfo>& out) = 0;
    struct Wanted {
        std::wstring name;
        bool driver = false;
    };
    // The configuration of each of these, in the same order. This is the slow part.
    virtual std::vector<ServiceConfig> configsOf(const std::vector<Wanted>& wanted) = 0;
    virtual ServiceStamp stampOf(const std::wstring& name, bool driver) = 0;

    // ---- the drivers, which are listed from the registry (see ServiceCatalog::Impl::listDrivers)
    virtual bool hasRegistry() const = 0;   // false: they have to come from list()
    // of the services and drivers, and of some that are neither
    virtual std::vector<std::wstring> keys() = 0;
    // From the registry alone. `type` says whether it is a driver at all; the rest is filled in only then.
    virtual ServiceConfig driverConfig(const std::wstring& name) = 0;
    virtual u32 driverStatus(const std::wstring& name, SERVICE_STATUS_PROCESS& status) = 0;   // a Win32 error
};

class ServiceSource {
public:
    virtual ~ServiceSource() = default;
    // Null: there is nobody to ask. `error` is why, and `what` what could not be done, up to a colon.
    virtual std::unique_ptr<ServiceLook> open(u32& error, const wchar_t*& what) = 0;
    virtual double seconds() = 0;   // on a clock that is never set: how long something is remembered goes by it
};

}   // namespace tw
