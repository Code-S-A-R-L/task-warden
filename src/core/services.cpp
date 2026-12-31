#include "core/services.h"

#include <shlwapi.h>

#include <exception>

#include "core/machine_registry.h"
#include "core/resilience.h"
#include "core/services_source.h"

namespace tw {

namespace {

using reg::openKey;
using RegKey = reg::OpenKey;

struct ScCloser {
    void operator()(SC_HANDLE h) const noexcept {
        if (h) CloseServiceHandle(h);
    }
};
using ScHandle = std::unique_ptr<SC_HANDLE__, ScCloser>;

constexpr wchar_t kServicesKey[] = L"SYSTEM\\CurrentControlSet\\Services";
constexpr size_t kLongestText = 64 * 1024;   // bytes of a registry text that are read at most
constexpr DWORD kEnumBuffer = 256 * 1024;    // bytes; one call is usually enough with this
constexpr size_t kConfigBuffer = 8 * 1024;   // bytes; enough for nearly every configuration, grown for the rest
constexpr size_t kParallelThreshold = 32;    // below this a few more threads cost more than they save
constexpr unsigned kMaxWorkers = 8;
// seconds a remembered configuration is good for, and up to as much again (see goodUntil)
constexpr double kConfigAge = 60.0;
constexpr double kTextAge = 600.0;   // the same for a text found through a reference
// and for one that could not be found: its library may be repaired meanwhile
constexpr double kMissingTextAge = 180.0;

ScHandle openScm(DWORD access = SC_MANAGER_CONNECT) {
    return ScHandle(OpenSCManagerW(nullptr, nullptr, access));
}

bool queryStatus(SC_HANDLE svc, SERVICE_STATUS_PROCESS& st) {
    DWORD needed = 0;
    return QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&st), sizeof(st), &needed) != 0;
}

// Joins its threads however the scope is left.
struct ThreadPool {
    std::vector<std::thread> threads;
    ~ThreadPool() {
        for (auto& t : threads)
            t.join();
    }
};

// Runs fn(manager, index, scratch) for every index, on a few threads when there are many. The
// service manager serialises the calls made through one handle, so each helper brings its own
// connection; one that gets none leaves its share to the others. The first exception any of them
// meets ends the work and is thrown here, once all of them have stopped.
template <class Fn>
void forEachParallel(SC_HANDLE scm, size_t count, Fn&& fn) {
    std::atomic<size_t> next{0};
    std::mutex failedMu;
    std::exception_ptr failed;
    auto work = [&](SC_HANDLE own) noexcept {
        try {
            const ScHandle opened = own ? ScHandle() : openScm();
            const SC_HANDLE manager = own ? own : opened.get();
            if (!manager) return;
            std::vector<BYTE> scratch(kConfigBuffer);
            for (size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
                fn(manager, i, scratch);
                heartbeat();
            }
        } catch (...) {
            next.store(count);
            std::lock_guard lk(failedMu);
            if (!failed) failed = std::current_exception();
        }
    };
    const unsigned workers =
        count < kParallelThreshold ? 1u : std::clamp(std::thread::hardware_concurrency(), 1u, kMaxWorkers);
    {
        ThreadPool helpers;
        try {
            helpers.threads.reserve(workers);
            for (unsigned t = 1; t < workers; ++t)
                helpers.threads.emplace_back([&work] {
                    setThreadRole(ThreadRole::Background);
                    work(nullptr);
                });
        } catch (const std::exception&) {
            // Out of threads or memory: whatever was started plus the calling thread finish the job.
        }
        work(scm);
    }
    if (failed) std::rethrow_exception(failed);
}

// ---------------------------------------------------------------- registry
RegKey openKey(HKEY parent, const wchar_t* name) {
    return openKey(parent, name, KEY_QUERY_VALUE);
}

bool readNumber(HKEY key, const wchar_t* value, DWORD& out) {
    DWORD type = 0, v = 0, size = sizeof(v);
    if (RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<BYTE*>(&v), &size) != ERROR_SUCCESS ||
        type != REG_DWORD || size != sizeof(v))
        return false;
    out = v;
    return true;
}

bool readText(HKEY key, const wchar_t* value, std::wstring& out) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD type = 0, size = 0;
        if (RegQueryValueExW(key, value, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || size > kLongestText)
            return false;
        if (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ) return false;
        std::wstring text(size / sizeof(wchar_t) + 1, L'\0');
        const LSTATUS r = RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<BYTE*>(text.data()), &size);
        if (r == ERROR_MORE_DATA) continue;   // it has grown since the first call
        if (r != ERROR_SUCCESS) return false;
        text.resize(wcsnlen(text.c_str(), size / sizeof(wchar_t)));
        out = type == REG_EXPAND_SZ ? expandEnv(text) : std::move(text);
        return true;
    }
    return false;
}

// When the values of a key, or the list of keys below it, last changed. 0: cannot be read.
u64 lastWriteTime(HKEY key) {
    FILETIME ft{};
    if (!key || RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                 nullptr, &ft) != ERROR_SUCCESS)
        return 0;
    return fileTimeToU64(ft);
}

// The name of the value under Services\<name>\StartOverride that applies to the running hardware configuration.
std::wstring hardwareConfigId() {
    DWORD id = 0;
    regReadDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\HardwareConfig\\Current", L"Id", id);
    return format(L"%lu", id);
}

// ---------------------------------------------------------------- command lines
// Splits at blanks outside double quotes; the quotes themselves are dropped.
std::vector<std::wstring> arguments(std::wstring_view line) {
    std::vector<std::wstring> out;
    std::wstring word;
    bool quoted = false, started = false;
    for (const wchar_t c : line) {
        if (c == L'"') {
            quoted = !quoted;
            started = true;
        } else if (!quoted && (c == L' ' || c == L'\t')) {
            if (started) out.push_back(word);
            word.clear();
            started = false;
        } else {
            word.push_back(c);
            started = true;
        }
    }
    if (started) out.push_back(word);
    return out;
}

// The service group a command line of Windows' service host names:
// "C:\Windows\system32\svchost.exe -k netsvcs -p" -> "netsvcs". Empty for any other program, also
// for one of the same name in another folder.
std::wstring svchostGroup(std::wstring_view commandLine) {
    const bool quoted = !commandLine.empty() && commandLine.front() == L'"';
    if (quoted) commandLine.remove_prefix(1);
    for (const wchar_t* folder : {L"\\System32", L"\\SysWOW64"}) {
        const std::wstring host = windowsDir() + folder + L"\\svchost.exe";
        if (!startsWithI(commandLine, host)) continue;
        std::wstring_view rest = commandLine.substr(host.size());
        if (quoted) {
            if (rest.empty() || rest.front() != L'"') return {};
            rest.remove_prefix(1);
        }
        if (!rest.empty() && rest.front() != L' ' && rest.front() != L'\t') return {};
        const std::vector<std::wstring> args = arguments(rest);
        for (size_t i = 0; i + 1 < args.size(); ++i)
            if (equalsI(args[i], L"-k") || equalsI(args[i], L"/k")) return args[i + 1];
        return {};
    }
    return {};
}

// ---------------------------------------------------------------- configuration
using Config = ServiceConfig;
using ConfigStamp = ServiceStamp;

// What is kept about a service or driver from one listing to the next.
struct Remembered {
    ConfigStamp stamp;
    double until = 0;
    bool driver = false;
    Config config;
};

// Until when something found now is believed: for `age` seconds and up to as much again, depending
// on its name, so that not everything falls due in the same refresh.
double goodUntil(double now, double age, const std::wstring& name) {
    return now + age * (1.0 + double(std::hash<std::wstring>()(name) % 1000) / 1000.0);
}

// QueryServiceConfig* into a reusable buffer, growing it when the service manager asks for more.
template <class Query>
bool queryGrow(std::vector<BYTE>& buf, Query&& query) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD needed = 0;
        if (query(buf.data(), static_cast<DWORD>(buf.size()), &needed)) return true;
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed <= buf.size()) return false;
        buf.resize(needed);
    }
    return false;
}

bool queryConfig(SC_HANDLE svc, std::vector<BYTE>& buf) {
    return queryGrow(buf, [&](BYTE* p, DWORD size, DWORD* needed) {
        return QueryServiceConfigW(svc, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(p), size, needed) != 0;
    });
}

bool queryConfig2(SC_HANDLE svc, DWORD level, std::vector<BYTE>& buf) {
    return queryGrow(buf, [&](BYTE* p, DWORD size, DWORD* needed) {
        return QueryServiceConfig2W(svc, level, p, size, needed) != 0;
    });
}

void apply(Config&& c, ServiceInfo& s) {
    s.description = std::move(c.description);
    s.binaryPath = std::move(c.binaryPath);
    s.account = std::move(c.account);
    s.group = std::move(c.group);
    s.startType = c.startType;
    s.delayedStart = c.delayedStart;
    s.triggerStart = c.triggerStart;
}

// ---------------------------------------------------------------- enumeration
// Lists what the service manager itself lists. Returns the error that ended it early, if any.
DWORD enumFromScm(SC_HANDLE scm, DWORD types, std::vector<ServiceInfo>& out) {
    std::vector<u8> buf(kEnumBuffer);
    return forEachService(scm, types, SERVICE_STATE_ALL, buf, [&out](const ENUM_SERVICE_STATUS_PROCESSW& e) {
        const auto& st = e.ServiceStatusProcess;
        ServiceInfo& s = out.emplace_back();
        s.name = e.lpServiceName;
        s.displayName = e.lpDisplayName ? e.lpDisplayName : e.lpServiceName;
        s.pid = st.dwProcessId;
        s.state = st.dwCurrentState;
        s.type = st.dwServiceType;
        s.controlsAccepted = st.dwControlsAccepted;
        s.isDriver = (st.dwServiceType & SERVICE_DRIVER) != 0;
    });
}

void note(ServiceList& list, DWORD error, const wchar_t* what) {
    if (list.error) return;   // the first one says enough
    list.error = error ? error : ERROR_GEN_FAILURE;
    list.message = what + errorMessage(list.error);
}

}   // namespace

u32 forEachService(SC_HANDLE manager, u32 types, u32 states, std::vector<u8>& buffer,
                   const std::function<void(const ENUM_SERVICE_STATUS_PROCESSW&)>& each) {
    if (buffer.size() < sizeof(ENUM_SERVICE_STATUS_PROCESSW)) buffer.resize(kEnumBuffer);
    DWORD resume = 0;
    for (;;) {
        DWORD needed = 0, count = 0;
        const BOOL ok = EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, types, states, buffer.data(),
                                              static_cast<DWORD>(buffer.size()), &needed, &count, &resume, nullptr);
        const DWORD error = ok ? NO_ERROR : GetLastError();
        if (error != NO_ERROR && error != ERROR_MORE_DATA) return error;
        const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buffer.data());
        for (DWORD i = 0; i < count; ++i)
            each(entries[i]);
        if (error == NO_ERROR) return NO_ERROR;
        // There is more: `resume` continues after the last returned entry. Only when not even one
        // entry fitted does the buffer itself have to grow.
        if (count == 0) {
            if (needed <= buffer.size()) return error;
            buffer.resize(needed);
        }
    }
}

struct ServiceCatalog::Impl {
    struct Text {
        std::wstring value;
        double until = 0;
    };
    using Configs = std::unordered_map<std::wstring, Remembered>;

    std::shared_ptr<ServiceSource> source;

    std::mutex mu;   // guards the three maps; never held across a call into Windows
    Configs services;
    Configs drivers;   // every key under Services seen while listing drivers, also those that are none
    std::unordered_map<std::wstring, Text> texts;   // by the reference they were found through

    std::optional<Remembered> recall(const Configs& from, const std::wstring& name, double now) {
        std::lock_guard lk(mu);
        const auto it = from.find(name);
        if (it == from.end() || now >= it->second.until) return std::nullopt;
        return it->second;
    }
    void remember(Configs& in, const std::wstring& name, const Remembered& what) {
        if (!what.stamp.key) return;
        std::lock_guard lk(mu);
        in.insert_or_assign(name, what);
    }
    // Forgets what is no longer installed, and the texts that are too old to be believed.
    void prune(Configs& from, const std::unordered_set<std::wstring>& installed, double now) {
        std::lock_guard lk(mu);
        std::erase_if(from, [&](const auto& e) { return !installed.contains(e.first); });
        std::erase_if(texts, [&](const auto& e) { return now >= e.second.until; });
    }

    std::wstring resolve(const std::wstring& raw);
    std::wstring describe(HKEY key);
    Config fromRegistry(HKEY key, const std::wstring& name, bool driver, const std::wstring& hardware);
    Config fromManager(SC_HANDLE scm, HKEY servicesKey, const std::wstring& name, bool driver, std::vector<BYTE>& buf);
    void fillConfigs(ServiceLook& look, std::vector<ServiceInfo>& list);
    void listDrivers(ServiceLook& look, ServiceDetail detail, ServiceList& out);
    std::optional<ServiceInfo> driverRow(ServiceLook& look, const std::wstring& name, double now, ServiceDetail detail,
                                         ServiceList& out);
};

// Turns "@file,-id" references into the text they stand for, and "@driver.inf,%key%;Literal" ones
// into the literal. A reference that leads nowhere gives the literal that came with it, or nothing.
std::wstring ServiceCatalog::Impl::resolve(const std::wstring& raw) {
    if (raw.empty() || raw[0] != L'@') return raw;
    const size_t semi = raw.find(L';');
    const std::wstring reference = raw.substr(0, semi);
    std::wstring literal = semi == std::wstring::npos ? std::wstring() : trim(std::wstring_view(raw).substr(semi + 1));
    // INF-localised strings carry their text after the ';'. The service manager looks the INF up
    // instead, which is what makes it spend up to hundreds of milliseconds on a single driver.
    if (containsI(reference, L".inf,")) return literal;

    const double now = monotonicSeconds();
    {
        std::lock_guard lk(mu);
        if (const auto it = texts.find(raw); it != texts.end() && now < it->second.until) return it->second.value;
    }
    wchar_t buf[2048];   // more than any display name or description that comes with Windows
    const bool found =
        haveDll(L"shlwapi.dll") && SUCCEEDED(SHLoadIndirectString(reference.c_str(), buf, _countof(buf), nullptr));
    Text text{found ? std::wstring(buf) : std::move(literal), goodUntil(now, found ? kTextAge : kMissingTextAge, raw)};
    std::wstring value = text.value;
    std::lock_guard lk(mu);
    texts.insert_or_assign(raw, std::move(text));   // failures too: they are the slow ones
    return value;
}

std::wstring ServiceCatalog::Impl::describe(HKEY key) {
    std::wstring raw;
    return key && readText(key, L"Description", raw) ? resolve(raw) : std::wstring();
}

// Reads the configuration straight from Services\<name>. Used for drivers (see listDrivers) and for
// the few services whose configuration the service manager will not hand out, so that their rows do
// not end up half empty. `key` may be null: nothing is known then.
Config ServiceCatalog::Impl::fromRegistry(HKEY key, const std::wstring& name, bool driver,
                                          const std::wstring& hardware) {
    Config c;
    DWORD start = 0;
    if (!key || !readNumber(key, L"Start", start)) return c;
    // Boot-start drivers for hardware this machine lacks are demoted per hardware configuration
    // (StartOverride\<config id>); the service manager reports the effective value, so do the same.
    if (const RegKey overrides = openKey(key, L"StartOverride")) readNumber(overrides.get(), hardware.c_str(), start);
    c.startType = start;
    readText(key, L"ImagePath", c.binaryPath);
    readText(key, L"ObjectName", c.account);
    c.group = svchostGroup(c.binaryPath);
    if (c.group.empty()) readText(key, L"Group", c.group);
    c.description = describe(key);
    if (driver) {
        // Same rules as the kernel loader: no ImagePath means System32\drivers\<name>.sys and
        // a relative path is relative to \SystemRoot. Delayed start and triggers do not apply.
        const bool rooted =
            !c.binaryPath.empty() && (c.binaryPath[0] == L'\\' || (c.binaryPath.size() > 1 && c.binaryPath[1] == L':'));
        if (c.binaryPath.empty())
            c.binaryPath = L"\\SystemRoot\\System32\\drivers\\" + name + L".sys";
        else if (!rooted)
            c.binaryPath = L"\\SystemRoot\\" + c.binaryPath;
        std::wstring shown;
        if (readText(key, L"DisplayName", shown)) c.displayName = resolve(shown);
        return c;
    }
    DWORD delayed = 0;
    if (start == SERVICE_AUTO_START && readNumber(key, L"DelayedAutostart", delayed)) c.delayedStart = delayed != 0;
    c.triggerStart = static_cast<bool>(openKey(key, L"TriggerInfo\\0"));
    return c;
}

// Asks the service manager for the configuration.
Config ServiceCatalog::Impl::fromManager(SC_HANDLE scm, HKEY servicesKey, const std::wstring& name, bool driver,
                                         std::vector<BYTE>& buf) {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_QUERY_CONFIG));
    // QueryServiceConfig fails outright (ERROR_MUI_FILE_NOT_FOUND and friends) for services
    // whose display name resource is missing, not only when access is denied.
    if (!svc || !queryConfig(svc.get(), buf))
        return fromRegistry(openKey(servicesKey, name.c_str()).get(), name, driver, hardwareConfigId());
    Config c;
    const auto* cfg = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(buf.data());
    c.startType = cfg->dwStartType;
    if (cfg->lpBinaryPathName) c.binaryPath = cfg->lpBinaryPathName;
    if (cfg->lpServiceStartName) c.account = cfg->lpServiceStartName;
    c.group = svchostGroup(c.binaryPath);
    if (c.group.empty() && cfg->lpLoadOrderGroup) c.group = cfg->lpLoadOrderGroup;

    if (queryConfig2(svc.get(), SERVICE_CONFIG_DESCRIPTION, buf)) {
        const auto* d = reinterpret_cast<const SERVICE_DESCRIPTIONW*>(buf.data());
        if (d->lpDescription) c.description = d->lpDescription;
    } else {
        c.description = describe(openKey(servicesKey, name.c_str()).get());
    }
    if (driver) return c;

    // The flag can linger in the registry after a service is switched to manual; it only
    // means something for automatic services.
    if (c.startType == SERVICE_AUTO_START && queryConfig2(svc.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO, buf))
        c.delayedStart =
            reinterpret_cast<const SERVICE_DELAYED_AUTO_START_INFO*>(buf.data())->fDelayedAutostart != FALSE;
    if (queryConfig2(svc.get(), SERVICE_CONFIG_TRIGGER_INFO, buf))
        c.triggerStart = reinterpret_cast<const SERVICE_TRIGGER_INFO*>(buf.data())->cTriggers > 0;
    return c;
}

// Adds the configuration to rows that came from the service manager. Asking for it costs the
// manager 0.3-1 ms a service (it looks the texts up again each time), so what was found is kept.
void ServiceCatalog::Impl::fillConfigs(ServiceLook& look, std::vector<ServiceInfo>& list) {
    const double now = source->seconds();
    std::vector<ConfigStamp> stamps(list.size());
    std::vector<size_t> missing;
    std::unordered_set<std::wstring> installed;
    for (size_t i = 0; i < list.size(); ++i) {
        installed.insert(list[i].name);
        stamps[i] = look.stampOf(list[i].name, false);
        std::optional<Remembered> known = recall(services, list[i].name, now);
        if (known && known->stamp == stamps[i])
            apply(std::move(known->config), list[i]);
        else
            missing.push_back(i);
    }
    prune(services, installed, now);
    if (missing.empty()) return;

    std::vector<ServiceLook::Wanted> wanted;
    wanted.reserve(missing.size());
    for (const size_t i : missing)
        wanted.push_back({list[i].name, list[i].isDriver});
    std::vector<Config> found = look.configsOf(wanted);
    found.resize(missing.size());
    for (size_t n = 0; n < missing.size(); ++n) {
        ServiceInfo& s = list[missing[n]];
        // The stamp predates the query, so a change racing with it costs one extra refresh
        // next time instead of leaving stale data behind.
        if (found[n].startType != kStartTypeUnknown)
            remember(services, s.name, {stamps[missing[n]], goodUntil(now, kConfigAge, s.name), s.isDriver, found[n]});
        apply(std::move(found[n]), s);
    }
}

// EnumServicesStatusEx looks every driver's display name up through its INF on each call and needs
// over a second for a few hundred drivers. Walking the Services key, and asking the service manager
// for nothing but each driver's status, yields the same rows in a fraction of that. The calling
// thread does it alone: this is repeated every few seconds while the page is open, and after the
// first time there is little left to read.
void ServiceCatalog::Impl::listDrivers(ServiceLook& look, ServiceDetail detail, ServiceList& out) {
    const double now = source->seconds();
    const std::vector<std::wstring> names = look.keys();   // (a service's name is that of its key)
    for (const std::wstring& name : names)
        if (std::optional<ServiceInfo> row = driverRow(look, name, now, detail, out))
            out.items.push_back(std::move(*row));
    prune(drivers, std::unordered_set<std::wstring>(names.begin(), names.end()), now);
}

// Nothing: what is under this key is no driver, or is there no more. An error is noted in `out`.
std::optional<ServiceInfo> ServiceCatalog::Impl::driverRow(ServiceLook& look, const std::wstring& name, double now,
                                                           ServiceDetail detail, ServiceList& out) {
    const ConfigStamp stamp = look.stampOf(name, true);
    if (!stamp.key) return std::nullopt;
    std::optional<Remembered> known = recall(drivers, name, now);
    if (known && known->stamp.key == stamp.key && !known->driver) return std::nullopt;
    if (!known || !(known->stamp == stamp)) {
        Remembered fresh;
        fresh.stamp = stamp;
        fresh.until = goodUntil(now, kConfigAge, name);
        fresh.config = look.driverConfig(name);
        fresh.driver = (fresh.config.type & SERVICE_DRIVER) != 0;
        if (!fresh.driver || fresh.config.startType != kStartTypeUnknown) remember(drivers, name, fresh);
        if (!fresh.driver) return std::nullopt;
        known = std::move(fresh);
    }

    ServiceInfo s;
    s.name = name;
    s.type = known->config.type;
    s.isDriver = true;
    SERVICE_STATUS_PROCESS st{};
    const u32 error = look.driverStatus(name, st);
    if (error == NO_ERROR) {
        if (!(st.dwServiceType & SERVICE_DRIVER)) return std::nullopt;
        s.type = st.dwServiceType;
        s.state = st.dwCurrentState;
        s.controlsAccepted = st.dwControlsAccepted;
    } else if (error == ERROR_SERVICE_DOES_NOT_EXIST || error == ERROR_INVALID_NAME) {
        return std::nullopt;   // a leftover registry key the service manager knows nothing about
    } else if (error != ERROR_ACCESS_DENIED) {
        note(out, error, L"The state of some drivers could not be read: ");
    }
    // Access denied: the driver exists but hides its status (state stays 0, "Unknown"). The
    // service manager's own enumeration silently drops these; showing them is more useful.
    s.displayName = known->config.displayName.empty() ? name : known->config.displayName;
    if (detail == ServiceDetail::Full) apply(std::move(known->config), s);
    return s;
}

// The services of this computer. What it reads goes through the catalog's memory for texts (resolve).
struct ServiceCatalog::OfThisComputer final : ServiceSource {
    explicit OfThisComputer(Impl& catalog) : catalog_(catalog) {}

    std::unique_ptr<ServiceLook> open(u32& error, const wchar_t*& what) override {
        error = NO_ERROR;
        if (!haveDll(L"advapi32.dll")) {
            error = ERROR_MOD_NOT_FOUND;
            what = L"Windows' service functions (advapi32.dll) cannot be used: ";
            return nullptr;
        }
        ScHandle manager = openScm(SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
        if (!manager) {
            error = GetLastError();
            what = L"Windows' service manager could not be reached: ";
            return nullptr;
        }
        return std::make_unique<Look>(catalog_, std::move(manager));
    }
    double seconds() override { return monotonicSeconds(); }

private:
    class Look final : public ServiceLook {
    public:
        Look(Impl& catalog, ScHandle manager)
            : catalog_(catalog), manager_(std::move(manager)),
              services_(openKey(HKEY_LOCAL_MACHINE, kServicesKey, KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE)) {}

        u32 list(u32 types, std::vector<ServiceInfo>& out) override { return enumFromScm(manager_.get(), types, out); }
        std::vector<ServiceConfig> configsOf(const std::vector<Wanted>& wanted) override {
            std::vector<ServiceConfig> found(wanted.size());
            forEachParallel(manager_.get(), wanted.size(), [&](SC_HANDLE manager, size_t i, std::vector<BYTE>& buf) {
                found[i] = catalog_.fromManager(manager, services_.get(), wanted[i].name, wanted[i].driver, buf);
            });
            return found;
        }
        ServiceStamp stampOf(const std::wstring& name, bool driver) override {
            const RegKey key = openKey(services_.get(), name.c_str());
            if (!key) return {};
            return {lastWriteTime(key.get()),
                    lastWriteTime(openKey(key.get(), driver ? L"StartOverride" : L"TriggerInfo").get())};
        }

        bool hasRegistry() const override { return static_cast<bool>(services_); }
        std::vector<std::wstring> keys() override { return reg::subKeysOf(services_.get()); }
        ServiceConfig driverConfig(const std::wstring& name) override {
            const RegKey key = openKey(services_.get(), name.c_str());
            DWORD type = 0;
            ServiceConfig c;
            if (key && readNumber(key.get(), L"Type", type) && (type & SERVICE_DRIVER)) {
                if (hardware_.empty()) hardware_ = hardwareConfigId();
                c = catalog_.fromRegistry(key.get(), name, true, hardware_);
            }
            c.type = type;
            return c;
        }
        u32 driverStatus(const std::wstring& name, SERVICE_STATUS_PROCESS& status) override {
            const ScHandle service(OpenServiceW(manager_.get(), name.c_str(), SERVICE_QUERY_STATUS));
            return service && queryStatus(service.get(), status) ? NO_ERROR : GetLastError();
        }

    private:
        Impl& catalog_;
        ScHandle manager_;
        RegKey services_;   // empty: the registry cannot be read
        std::wstring hardware_;
    };
    Impl& catalog_;
};

ServiceCatalog::ServiceCatalog() : impl_(std::make_unique<Impl>()) {
    impl_->source = std::make_shared<OfThisComputer>(*impl_);
}
ServiceCatalog::ServiceCatalog(std::shared_ptr<ServiceSource> source) : impl_(std::make_unique<Impl>()) {
    impl_->source = std::move(source);
}
ServiceCatalog::~ServiceCatalog() = default;

void ServiceCatalog::clear() {
    std::lock_guard lk(impl_->mu);
    impl_->services.clear();
    impl_->drivers.clear();
    impl_->texts.clear();
}

size_t ServiceCatalog::remembered() {
    std::lock_guard lk(impl_->mu);
    return impl_->services.size() + impl_->drivers.size() + impl_->texts.size();
}

ServiceList ServiceCatalog::list(ServiceKinds kinds, ServiceDetail detail) {
    ServiceList out;
    u32 unreachable = NO_ERROR;
    const wchar_t* what = L"";
    const std::unique_ptr<ServiceLook> look = impl_->source->open(unreachable, what);
    if (!look) {
        note(out, unreachable, what);
        return out;
    }
    const bool wantDrivers = kinds != ServiceKinds::Services, fromRegistry = wantDrivers && look->hasRegistry();
    u32 fromManager = kinds == ServiceKinds::Drivers ? 0 : SERVICE_WIN32;
    if (wantDrivers && !fromRegistry) fromManager |= SERVICE_DRIVER;
    if (fromManager) {
        if (const u32 error = look->list(fromManager, out.items)) note(out, error, L"The list is not complete: ");
        if (detail == ServiceDetail::Full) impl_->fillConfigs(*look, out.items);
    }
    if (fromRegistry) impl_->listDrivers(*look, detail, out);
    return out;
}

ServiceList listServices(ServiceKinds kinds, ServiceDetail detail) {
    // Never destroyed: a listing on another thread may still be under way when the program ends.
    static ServiceCatalog* const shared = new ServiceCatalog;
    return shared->list(kinds, detail);
}

std::vector<ServiceInfo> enumServices(bool includeDrivers, bool withDetails) {
    return listServices(includeDrivers ? ServiceKinds::Both : ServiceKinds::Services,
                        withDetails ? ServiceDetail::Full : ServiceDetail::Basic)
        .items;
}

// ================================================================ names
const wchar_t* serviceStateName(u32 state) {
    switch (state) {
        case SERVICE_STOPPED: return L"Stopped";
        case SERVICE_START_PENDING: return L"Starting";
        case SERVICE_STOP_PENDING: return L"Stopping";
        case SERVICE_RUNNING: return L"Running";
        case SERVICE_CONTINUE_PENDING: return L"Resuming";
        case SERVICE_PAUSE_PENDING: return L"Pausing";
        case SERVICE_PAUSED: return L"Paused";
        default: return L"Unknown";
    }
}

std::wstring serviceStartTypeName(u32 startType, bool delayed, bool trigger) {
    std::wstring out;
    switch (startType) {
        case SERVICE_BOOT_START: out = L"Boot"; break;
        case SERVICE_SYSTEM_START: out = L"System"; break;
        case SERVICE_AUTO_START: out = L"Automatic"; break;
        case SERVICE_DEMAND_START: out = L"Manual"; break;
        case SERVICE_DISABLED: return L"Disabled";   // triggers cannot start a disabled service
        default: return {};
    }
    delayed = delayed && startType == SERVICE_AUTO_START;
    if (delayed && trigger)
        out += L" (Delayed, Trigger)";
    else if (delayed)
        out += L" (Delayed)";
    else if (trigger)
        out += L" (Trigger)";
    return out;
}

std::wstring serviceTypeName(u32 type) {
    std::wstring out;
    if (type & SERVICE_KERNEL_DRIVER)
        out = L"Kernel driver";
    else if (type & SERVICE_FILE_SYSTEM_DRIVER)
        out = L"File system driver";
    else if (type & SERVICE_ADAPTER)
        out = L"Adapter";
    else if (type & SERVICE_RECOGNIZER_DRIVER)
        out = L"Recognizer driver";
    else if (type & SERVICE_WIN32_OWN_PROCESS)
        out = L"Own process";
    else if (type & SERVICE_WIN32_SHARE_PROCESS)
        out = L"Shared process";
    else
        return format(L"Type 0x%X", type);

    std::vector<const wchar_t*> notes;
    // Both bits at once: a shared (svchost) service that Windows currently runs in a process of its own.
    if ((type & SERVICE_WIN32) == SERVICE_WIN32) notes.push_back(L"split");
    // Per-user services: the template is registered once, an instance is spawned per logon.
    if (type & SERVICE_USERSERVICE_INSTANCE)
        notes.push_back(L"user instance");
    else if (type & SERVICE_USER_SERVICE)
        notes.push_back(L"user template");
    if (type & SERVICE_INTERACTIVE_PROCESS) notes.push_back(L"interactive");
    if (type & SERVICE_PKG_SERVICE) notes.push_back(L"packaged");
    for (size_t i = 0; i < notes.size(); ++i) {
        out += i == 0 ? L" (" : L", ";
        out += notes[i];
    }
    if (!notes.empty()) out += L')';
    return out;
}

// ================================================================ control
namespace {

using Kind = ServiceResult::Kind;

constexpr int kMaxDependencyDepth = 32;
constexpr u32 kStartStopMs = 15000, kRestartMs = 30000, kPauseMs = 10000;   // waiting times when the caller names none

u32 usualTimeout(ServiceCommand command) {
    switch (command) {
        case ServiceCommand::Restart: return kRestartMs;
        case ServiceCommand::Pause:
        case ServiceCommand::Continue: return kPauseMs;
        default: return kStartStopMs;
    }
}

ServiceResult failure(Kind kind, DWORD error, std::wstring message) {
    ServiceResult r;
    r.kind = kind;
    r.error = error;
    r.message = std::move(message);
    return r;
}
ServiceResult failure(DWORD error) {
    return failure(Kind::Failed, error, errorMessage(error));
}

// Runs fn; when it ends in an exception (there is no memory left) that becomes a result like any
// other. The message must not be empty then: that would mean success.
template <class Fn>
ServiceResult withoutThrowing(Fn&& fn) noexcept {
    try {
        return fn();
    } catch (...) {
        ServiceResult r;
        r.kind = Kind::Failed;
        r.error = ERROR_NOT_ENOUGH_MEMORY;
        try {
            r.message = L"There is not enough memory to finish this.";
        } catch (...) {
            r.message = L"Failed.";   // (short enough to be kept inside the string object)
        }
        return r;
    }
}

// Null, with the reason in `r`, when the service manager cannot be reached.
ScHandle connect(ServiceResult& r) {
    if (!haveDll(L"advapi32.dll")) {
        r = failure(Kind::NoManager, ERROR_MOD_NOT_FOUND, L"Windows' service functions (advapi32.dll) cannot be used.");
        return nullptr;
    }
    ScHandle scm = openScm();
    if (!scm) {
        const DWORD error = GetLastError();
        r = failure(Kind::NoManager, error, L"Windows' service manager could not be reached: " + errorMessage(error));
    }
    return scm;
}

// ---------------------------------------------------------------- one service
ServiceResult gaveUp(const SERVICE_STATUS_PROCESS& st) {
    const DWORD code = st.dwWin32ExitCode;
    if (code == ERROR_SERVICE_SPECIFIC_ERROR)
        return failure(Kind::GaveUp, code,
                       format(L"The service stopped with service-specific error %lu (0x%08lX).",
                              st.dwServiceSpecificExitCode, st.dwServiceSpecificExitCode));
    if (code != NO_ERROR && code != ERROR_SERVICE_NEVER_STARTED)
        return failure(Kind::GaveUp, code, L"The service stopped: " + errorMessage(code));
    return failure(Kind::GaveUp, NO_ERROR, L"The service stopped unexpectedly.");
}

// Polls until the service reaches `target` or the deadline (GetTickCount64) passes. Landing in
// STOPPED while waiting for anything else means the service gave up, so that is reported at
// once instead of waiting out the timeout.
ServiceResult waitForState(SC_HANDLE svc, DWORD target, u64 deadline) {
    for (;;) {
        SERVICE_STATUS_PROCESS st{};
        if (!queryStatus(svc, st)) return failure(GetLastError());
        if (st.dwCurrentState == target) return {};
        if (st.dwCurrentState == SERVICE_STOPPED) return gaveUp(st);
        const u64 now = GetTickCount64();
        if (now >= deadline)
            return failure(Kind::TimedOut, NO_ERROR,
                           format(L"Timed out waiting for the service to reach the \"%s\" state (it is still \"%s\").",
                                  serviceStateName(target), serviceStateName(st.dwCurrentState)));
        // The documentation suggests polling at a tenth of the wait hint, but hints of 30+ s are
        // common and would make quick transitions look sluggish, so the interval is clamped tightly.
        const u64 interval = std::clamp<u64>(st.dwWaitHint / 10, 25, 250);
        Sleep(static_cast<DWORD>(std::min(interval, deadline - now)));
    }
}

ServiceResult startOne(SC_HANDLE scm, const std::wstring& name, u32 timeoutMs) {
    const u64 deadline = GetTickCount64() + timeoutMs;
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_START | SERVICE_QUERY_STATUS));
    if (!svc) return failure(GetLastError());
    SERVICE_STATUS_PROCESS st{};
    if (!queryStatus(svc.get(), st)) return failure(GetLastError());

    // A service that is still shutting down rejects StartService; let it finish first.
    if (st.dwCurrentState == SERVICE_STOP_PENDING) {
        if (ServiceResult r = waitForState(svc.get(), SERVICE_STOPPED, deadline); !r.ok()) return r;
        st.dwCurrentState = SERVICE_STOPPED;
    }
    if (st.dwCurrentState == SERVICE_STOPPED) {
        if (!StartServiceW(svc.get(), 0, nullptr)) {
            const DWORD error = GetLastError();
            if (error != ERROR_SERVICE_ALREADY_RUNNING) return failure(error);
        }
    } else if (st.dwCurrentState != SERVICE_START_PENDING) {
        return {};   // running or paused: it is already started
    }
    return waitForState(svc.get(), SERVICE_RUNNING, deadline);
}

// Stops one service; nothing that depends on it may be running any more. `asked`: it was running,
// and is stopping or stopped now, whatever the result says about how far it has got.
ServiceResult stopOne(SC_HANDLE scm, const std::wstring& name, u32 timeoutMs, bool& asked) {
    asked = false;
    const u64 deadline = GetTickCount64() + timeoutMs;
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS));
    if (!svc) return failure(GetLastError());
    SERVICE_STATUS_PROCESS st{};
    if (!queryStatus(svc.get(), st)) return failure(GetLastError());

    // A service in the middle of starting cannot accept a stop; wait until it has settled. How the
    // wait ends does not matter: the state is asked for again.
    if (st.dwCurrentState == SERVICE_START_PENDING) {
        (void)waitForState(svc.get(), SERVICE_RUNNING, deadline);
        if (!queryStatus(svc.get(), st)) return failure(GetLastError());
    }
    if (st.dwCurrentState == SERVICE_STOPPED) return {};
    if (st.dwCurrentState != SERVICE_STOP_PENDING) {
        SERVICE_STATUS ignored{};
        if (!ControlService(svc.get(), SERVICE_CONTROL_STOP, &ignored)) {
            const DWORD error = GetLastError();
            if (error == ERROR_SERVICE_NOT_ACTIVE) return {};
            // Raced with a stop that somebody else requested: just wait for that one.
            const bool alreadyStopping =
                error == ERROR_SERVICE_CANNOT_ACCEPT_CTRL && queryStatus(svc.get(), st) &&
                (st.dwCurrentState == SERVICE_STOP_PENDING || st.dwCurrentState == SERVICE_STOPPED);
            if (!alreadyStopping) return failure(error);
        }
    }
    asked = true;
    return waitForState(svc.get(), SERVICE_STOPPED, deadline);
}

bool isRunning(SC_HANDLE scm, const std::wstring& name) noexcept {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_QUERY_STATUS));
    SERVICE_STATUS_PROCESS st{};
    return svc && queryStatus(svc.get(), st) && st.dwCurrentState == SERVICE_RUNNING;
}

ServiceResult pauseOrContinue(SC_HANDLE scm, const std::wstring& name, bool pause, u32 timeoutMs) {
    const u64 deadline = GetTickCount64() + timeoutMs;
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_PAUSE_CONTINUE | SERVICE_QUERY_STATUS));
    if (!svc) return failure(GetLastError());
    const DWORD target = pause ? SERVICE_PAUSED : SERVICE_RUNNING;
    SERVICE_STATUS_PROCESS st{};
    if (!queryStatus(svc.get(), st)) return failure(GetLastError());
    if (st.dwCurrentState == target) return {};
    SERVICE_STATUS ignored{};
    if (!ControlService(svc.get(), pause ? SERVICE_CONTROL_PAUSE : SERVICE_CONTROL_CONTINUE, &ignored))
        return failure(GetLastError());
    return waitForState(svc.get(), target, deadline);
}

// ---------------------------------------------------------------- a service and what depends on it
bool contains(const std::vector<std::wstring>& list, const std::wstring& name) {
    return std::any_of(list.begin(), list.end(), [&](const std::wstring& x) { return equalsI(x, name); });
}

void leaveOut(std::vector<std::wstring>& list, const std::wstring& name) {
    std::erase_if(list, [&](const std::wstring& x) { return equalsI(x, name); });
}

std::wstring joined(const std::vector<std::wstring>& names) {
    std::wstring out;
    for (const std::wstring& n : names)
        out += (out.empty() ? L"" : L", ") + n;
    return out;
}

// The running services that depend on `svc`, in the order they have to be stopped (the reverse of
// the one they start in).
DWORD activeDependents(SC_HANDLE svc, std::vector<std::wstring>& out) {
    std::vector<BYTE> buf;
    for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD needed = 0, count = 0;
        auto* entries = buf.empty() ? nullptr : reinterpret_cast<ENUM_SERVICE_STATUSW*>(buf.data());
        if (EnumDependentServicesW(svc, SERVICE_ACTIVE, entries, static_cast<DWORD>(buf.size()), &needed, &count)) {
            for (DWORD i = 0; entries && i < count; ++i)
                out.emplace_back(entries[i].lpServiceName);
            return NO_ERROR;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_MORE_DATA) return error;
        buf.resize(needed);
    }
    return ERROR_MORE_DATA;   // more of them at every try
}

// Adds everything running that depends on `name`, directly or through another service, to `out`:
// each after whatever depends on it in turn. Returns the first error; the rest is still collected.
DWORD addDependents(SC_HANDLE scm, const std::wstring& name, int depth, std::vector<std::wstring>& out) {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_ENUMERATE_DEPENDENTS));
    if (!svc) return GetLastError();
    std::vector<std::wstring> direct;
    DWORD first = activeDependents(svc.get(), direct);
    for (const std::wstring& dependent : direct) {
        if (depth >= kMaxDependencyDepth || contains(out, dependent)) continue;
        const DWORD error = addDependents(scm, dependent, depth + 1, out);
        if (first == NO_ERROR) first = error;
        if (!contains(out, dependent)) out.push_back(dependent);
    }
    return first;
}

// Why `name` is not to be stopped: for its own sake, or for that of something that would have to go
// down with it.
std::wstring stopRefusal(const std::wstring& name, const std::vector<std::wstring>& dependents) {
    if (std::wstring refusal = serviceRefusal(name); !refusal.empty()) return refusal;
    for (const std::wstring& d : dependents)
        if (!serviceRefusal(d).empty())
            return L"Windows does not work without the service " + d + L", which needs " + name + L" to run, so " +
                   name + L" is left as it is.";
    return {};
}

// Starts what was stopped again, last stopped first, so that each finds what it depends on running.
// Every one is tried, whatever becomes of the others. What is not running afterwards is added to
// `r`, with the reasons, for a sentence, in `reasons`.
void bringBack(SC_HANDLE scm, const std::vector<std::wstring>& down, u32 timeoutMs, ServiceResult& r,
               std::wstring& reasons) noexcept {
    std::vector<std::pair<const std::wstring*, ServiceResult>> failed;
    for (size_t i = down.size(); i-- > 0;) {
        try {
            ServiceResult started = startOne(scm, down[i], timeoutMs);
            if (!started.ok()) failed.emplace_back(&down[i], std::move(started));
        } catch (const std::exception&) {
            // No memory to say what became of this one; the next is tried all the same.
        }
    }
    try {
        for (const auto& [name, why] : failed) {
            // Starting one service makes Windows start those it needs: this one may be up by now.
            if (isRunning(scm, *name)) continue;
            r.stillStopped.push_back(*name);
            if (!r.error) r.error = why.error;
            reasons += (reasons.empty() ? L"" : L"; ") + *name + L" (" + why.message + L")";
        }
    } catch (const std::exception&) {}
}

// Stops `name`, and before it everything that runs and depends on it. What was taken down is in
// `down`, in the order in which that happened, also when it fails. `reachedIt`: the dependents are
// down, and the result is about the service itself.
ServiceResult stopWithDependents(SC_HANDLE scm, const std::wstring& name, const std::vector<std::wstring>& dependents,
                                 u32 timeoutMs, std::vector<std::wstring>& down, bool& reachedIt) {
    // Whatever needs memory comes before a service is touched: one that was stopped must not be
    // forgotten for want of some.
    down.reserve(dependents.size() + 1);
    reachedIt = false;
    for (const std::wstring& d : dependents) {
        std::wstring entry = d;
        bool asked = false;
        ServiceResult r = withoutThrowing([&] { return stopOne(scm, d, timeoutMs, asked); });
        if (asked) down.push_back(std::move(entry));
        if (!r.ok()) {
            r.message = L"Could not stop dependent service \"" + d + L"\": " + r.message;
            return r;
        }
    }
    reachedIt = true;
    std::wstring entry = name;
    bool asked = false;
    ServiceResult r = withoutThrowing([&] { return stopOne(scm, name, timeoutMs, asked); });
    if (asked) down.push_back(std::move(entry));
    return r;
}

ServiceResult stopService(SC_HANDLE scm, const std::wstring& name, u32 timeoutMs, bool restart) {
    std::vector<std::wstring> dependents;
    addDependents(scm, name, 0, dependents);   // (when one could not be found out about, Windows refuses the stop)
    if (std::wstring refusal = stopRefusal(name, dependents); !refusal.empty())
        return failure(Kind::Refused, NO_ERROR, std::move(refusal));

    std::vector<std::wstring> down;
    std::wstring reasons;
    bool reachedIt = false;
    ServiceResult r;
    try {
        r = stopWithDependents(scm, name, dependents, timeoutMs, down, reachedIt);
    } catch (const std::exception&) {
        bringBack(scm, down, timeoutMs, r, reasons);
        throw;
    }
    const bool stopping = !r.ok() && r.kind == Kind::TimedOut && reachedIt;   // it has been told to stop, and will
    if (!r.ok() && !stopping) {
        bringBack(scm, down, timeoutMs, r, reasons);
        if (!r.stillStopped.empty())
            r.message += L" It was not possible to start these services again: " + reasons + L".";
        return r;
    }
    const bool ranBefore = contains(down, name);
    leaveOut(down, name);
    if (!restart) {
        if (r.ok()) {
            r.stopped = std::move(down);
        } else {   // what depends on it cannot run without it
            r.stillStopped = std::move(down);
            if (!r.stillStopped.empty()) r.message += L" Stopped along with it: " + joined(r.stillStopped) + L".";
        }
        return r;
    }

    // Starting it waits until it has stopped, with a waiting time of its own. What depended on it is
    // started also when that fails: it makes Windows try the service itself once more.
    r = withoutThrowing([&] { return startOne(scm, name, timeoutMs); });
    ServiceResult others;
    bringBack(scm, down, timeoutMs, others, reasons);
    if (!r.ok() && isRunning(scm, name)) r = {};
    r.stillStopped = std::move(others.stillStopped);
    if (r.ok()) {
        if (r.stillStopped.empty()) return r;
        r.kind = Kind::Incomplete;
        r.error = others.error;
        r.message =
            L"The service was restarted, but these services that depend on it could not be started: " + reasons + L".";
        return r;
    }
    if (!r.stillStopped.empty())
        r.message += L" Not running any more either, because they depend on it: " + joined(r.stillStopped) + L".";
    if (ranBefore) r.stillStopped.insert(r.stillStopped.begin(), name);
    return r;
}

// ---------------------------------------------------------------- start type
struct StartSetting {
    bool known = false;
    bool driver = false;
    u32 type = kStartTypeUnknown;
    bool delayed = false;
};

StartSetting currentStart(SC_HANDLE svc, const std::wstring& name) {
    StartSetting s;
    std::vector<BYTE> buf(kConfigBuffer);
    if (queryConfig(svc, buf)) {
        const auto* cfg = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(buf.data());
        s.known = true;
        s.driver = (cfg->dwServiceType & SERVICE_DRIVER) != 0;
        s.type = cfg->dwStartType;
    } else if (const RegKey key = openKey(HKEY_LOCAL_MACHINE, (std::wstring(kServicesKey) + L"\\" + name).c_str())) {
        // (see fromManager)
        DWORD type = 0, start = 0;
        if (readNumber(key.get(), L"Type", type) && readNumber(key.get(), L"Start", start)) {
            s.known = true;
            s.driver = (type & SERVICE_DRIVER) != 0;
            s.type = start;
        }
    }
    if (queryConfig2(svc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, buf))
        s.delayed = reinterpret_cast<const SERVICE_DELAYED_AUTO_START_INFO*>(buf.data())->fDelayedAutostart != FALSE;
    return s;
}

bool setType(SC_HANDLE svc, u32 type) {
    return ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, type, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr,
                                nullptr, nullptr, nullptr) != 0;
}

bool setDelayed(SC_HANDLE svc, bool delayed) {
    SERVICE_DELAYED_AUTO_START_INFO info{delayed ? TRUE : FALSE};
    return ChangeServiceConfig2W(svc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &info) != 0;
}

ServiceResult changeStartType(SC_HANDLE scm, const std::wstring& name, u32 startType, bool delayed) {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_CHANGE_CONFIG | SERVICE_QUERY_CONFIG));
    if (!svc) return failure(GetLastError());
    const StartSetting before = currentStart(svc.get(), name);
    if (startType == SERVICE_DISABLED && before.type != SERVICE_DISABLED)
        if (std::wstring refusal = serviceRefusal(name); !refusal.empty())
            return failure(Kind::Refused, NO_ERROR, std::move(refusal));
    const bool startsWindows = before.type == SERVICE_BOOT_START || before.type == SERVICE_SYSTEM_START;
    if (startsWindows && startType != before.type)
        return failure(
            Kind::Refused, NO_ERROR,
            name + L" is loaded while Windows starts. Without it Windows may not start again, so it is left as it is.");
    const bool offered =
        startType == SERVICE_AUTO_START || startType == SERVICE_DEMAND_START || startType == SERVICE_DISABLED;
    if (!offered && !startsWindows)
        return failure(Kind::Failed, ERROR_INVALID_PARAMETER, name + L" cannot be started in this way.");

    if (!setType(svc.get(), startType)) return failure(GetLastError());
    if (before.driver) return {};   // delayed start is a matter of services only
    if (startType != SERVICE_AUTO_START) {
        // Left in place, the flag would come back with the next change to Automatic, whoever makes
        // it. It means nothing until then, so a failure to clear it is not worth reporting.
        if (before.delayed) setDelayed(svc.get(), false);
        return {};
    }
    if (delayed == before.delayed || setDelayed(svc.get(), delayed)) return {};
    const DWORD error = GetLastError();
    const bool changed = before.type != startType;
    const bool takenBack = changed && before.known && setType(svc.get(), before.type);
    std::wstring why = std::wstring(delayed ? L"The delayed start could not be set: "
                                            : L"The delayed start could not be switched off: ") +
                       errorMessage(error);
    if (!changed) return failure(Kind::Failed, error, std::move(why));
    if (takenBack) return failure(Kind::Failed, error, why + L" The startup type was left as it was.");
    return failure(Kind::Incomplete, error, why + L" The startup type itself was changed to Automatic.");
}

}   // namespace

std::wstring serviceRefusal(const std::wstring& name) {
    // Without these Windows does not start, cannot sign anyone in, or cannot ask for administrator
    // rights again - which is what turning them back on would take.
    static constexpr const wchar_t* kVital[] = {L"RpcSs",
                                                L"RpcEptMapper",
                                                L"DcomLaunch",
                                                L"LSM",
                                                L"SamSs",
                                                L"BrokerInfrastructure",
                                                L"ProfSvc",
                                                L"Power",
                                                L"PlugPlay",
                                                L"CoreMessagingRegistrar",
                                                L"SystemEventsBroker",
                                                L"UserManager",
                                                L"gpsvc",
                                                L"Schedule",
                                                L"EventLog",
                                                L"StateRepository",
                                                L"nsi",
                                                L"BFE",
                                                L"Appinfo"};
    for (const wchar_t* vital : kVital)
        if (equalsI(name, vital))
            return L"Windows does not work without the service " + name + L", so it is left as it is.";
    return {};
}

std::vector<std::wstring> serviceActiveDependents(const std::wstring& name, u32* error) {
    std::vector<std::wstring> out;
    ServiceResult r;
    const ScHandle scm = connect(r);
    const DWORD failed = scm ? addDependents(scm.get(), name, 0, out) : r.error;
    if (error) *error = failed;
    return out;
}

ServiceResult serviceControl(const std::wstring& name, ServiceCommand command, u32 timeoutMs) {
    return withoutThrowing([&]() -> ServiceResult {
        const u32 wait = timeoutMs ? timeoutMs : usualTimeout(command);
        ServiceResult r;
        const ScHandle scm = connect(r);
        if (!scm) return r;
        switch (command) {
            case ServiceCommand::Start: return startOne(scm.get(), name, wait);
            case ServiceCommand::Stop: return stopService(scm.get(), name, wait, false);
            case ServiceCommand::Restart: return stopService(scm.get(), name, wait, true);
            case ServiceCommand::Pause:
                if (std::wstring refusal = serviceRefusal(name); !refusal.empty())
                    return failure(Kind::Refused, NO_ERROR, std::move(refusal));
                return pauseOrContinue(scm.get(), name, true, wait);
            case ServiceCommand::Continue: return pauseOrContinue(scm.get(), name, false, wait);
        }
        return failure(ERROR_INVALID_PARAMETER);
    });
}

ServiceResult serviceChangeStartType(const std::wstring& name, u32 startType, bool delayed) {
    return withoutThrowing([&]() -> ServiceResult {
        ServiceResult r;
        const ScHandle scm = connect(r);
        return scm ? changeStartType(scm.get(), name, startType, delayed) : r;
    });
}

std::wstring serviceStart(const std::wstring& name, u32 timeoutMs) {
    return serviceControl(name, ServiceCommand::Start, timeoutMs).message;
}
std::wstring serviceStop(const std::wstring& name, u32 timeoutMs) {
    return serviceControl(name, ServiceCommand::Stop, timeoutMs).message;
}
std::wstring serviceRestart(const std::wstring& name, u32 timeoutMs) {
    return serviceControl(name, ServiceCommand::Restart, timeoutMs).message;
}
std::wstring servicePause(const std::wstring& name, u32 timeoutMs) {
    return serviceControl(name, ServiceCommand::Pause, timeoutMs).message;
}
std::wstring serviceContinue(const std::wstring& name, u32 timeoutMs) {
    return serviceControl(name, ServiceCommand::Continue, timeoutMs).message;
}
std::wstring serviceSetStartType(const std::wstring& name, u32 startType, bool delayed) {
    return serviceChangeStartType(name, startType, delayed).message;
}

}   // namespace tw
