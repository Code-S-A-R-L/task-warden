// Tests for core/services: the list of services and drivers, checked against what Windows' service
// manager says when it is asked directly, and what happens to commands that cannot be carried out.
//
// No real service is ever given a command here. What can be tried without one is tried with a name
// that no service has; that a service really starts, stops and comes back is for a machine that may
// be broken.
#include "harness.h"

#include "core/services.h"

#include <winsvc.h>

using namespace tests;

namespace {

struct ScCloser {
    void operator()(SC_HANDLE h) const noexcept { CloseServiceHandle(h); }
};
using ScHandle = std::unique_ptr<SC_HANDLE__, ScCloser>;

ScHandle connect(DWORD access) {
    ScHandle scm(OpenSCManagerW(nullptr, nullptr, access));
    if (!scm) abandon(L"the service manager cannot be asked: " + errorMessage(GetLastError()));
    return scm;
}

using ByName = std::map<std::wstring, ServiceInfo>;
ByName byName(const std::vector<ServiceInfo>& list) {
    ByName out;
    for (const auto& s : list)
        out.emplace(toLower(s.name), s);
    return out;
}

ByName listed(ServiceCatalog& catalog, ServiceKinds kinds, ServiceDetail detail) {
    const ServiceList list = catalog.list(kinds, detail);
    expect(list.error == 0 && list.message.empty() && !list.items.empty(), L"the list is complete", list.message);
    const ByName out = byName(list.items);
    expect(out.size() == list.items.size(), L"no name is listed twice",
           format(L"%zu names in %zu rows", out.size(), list.items.size()));
    return out;
}

// Which fields of the configuration differ. (Not the state: that is another one a moment later.)
std::wstring differences(const ServiceInfo& a, const ServiceInfo& b) {
    std::wstring out;
    const auto text = [&](const wchar_t* field, const std::wstring& x, const std::wstring& y) {
        if (x != y) out += std::wstring(field) + L" [" + x.substr(0, 60) + L"] / [" + y.substr(0, 60) + L"]; ";
    };
    text(L"display name", a.displayName, b.displayName);
    text(L"description", a.description, b.description);
    text(L"path", a.binaryPath, b.binaryPath);
    text(L"account", a.account, b.account);
    text(L"group", a.group, b.group);
    text(L"start", format(L"%u %d %d", a.startType, a.delayedStart, a.triggerStart),
         format(L"%u %d %d", b.startType, b.delayedStart, b.triggerStart));
    text(L"kind", format(L"%d", a.isDriver), format(L"%d", b.isDriver));
    return out;
}

// Services come and go, and are configured, while two lists are made. A comparison is therefore
// repeated: a difference that is a defect is there every time.
void checkAgreement(const std::wstring& what, const std::function<std::vector<std::wstring>()>& compare) {
    std::vector<std::wstring> found;
    for (int attempt = 0; attempt < 3; ++attempt) {
        found = compare();
        if (found.empty()) break;
    }
    for (size_t i = 0; i < found.size() && i < 8; ++i)
        note(L"%s", found[i].c_str());
    expect(found.empty(), what, format(L"%zu differences", found.size()));
}

// Names in one list and not in the other, and rows whose configuration differs.
std::vector<std::wstring> compareLists(const ByName& a, const ByName& b, bool configuration) {
    std::vector<std::wstring> out;
    for (const auto& [key, s] : a) {
        const auto it = b.find(key);
        if (it == b.end())
            out.push_back(s.name + L" is missing from the second list");
        else if (configuration) {
            if (const std::wstring d = differences(s, it->second); !d.empty()) out.push_back(s.name + L": " + d);
        } else if (s.displayName != it->second.displayName || s.isDriver != it->second.isDriver) {
            out.push_back(s.name + L": another display name or kind");
        }
    }
    for (const auto& [key, s] : b)
        if (!a.contains(key)) out.push_back(s.name + L" is missing from the first list");
    return out;
}

// ---------------------------------------------------------------- listing
void testLists() {
    ServiceCatalog catalog;
    const double t0 = monotonicSeconds();
    const ByName services = listed(catalog, ServiceKinds::Services, ServiceDetail::Full);
    const double t1 = monotonicSeconds();
    const ByName drivers = listed(catalog, ServiceKinds::Drivers, ServiceDetail::Full);
    const double t2 = monotonicSeconds();
    note(L"first time: %zu services in %.0f ms, %zu drivers in %.0f ms", services.size(), (t1 - t0) * 1000,
         drivers.size(), (t2 - t1) * 1000);
    CHECK(std::none_of(services.begin(), services.end(), [](const auto& e) { return e.second.isDriver; }));
    CHECK(std::all_of(drivers.begin(), drivers.end(), [](const auto& e) { return e.second.isDriver; }));

    // Two that every Windows has, one of each kind.
    const auto rpc = services.find(L"rpcss"), tcp = drivers.find(L"tcpip");
    if (CHECK(rpc != services.end())) {
        const ServiceInfo& s = rpc->second;
        CHECK(s.state == SERVICE_RUNNING && s.pid != 0 && s.startType == SERVICE_AUTO_START && !s.displayName.empty() &&
              !s.description.empty() && !s.account.empty());
        CHECK(containsI(s.binaryPath, L"svchost.exe") && !s.group.empty());
    }
    if (CHECK(tcp != drivers.end())) {
        const ServiceInfo& d = tcp->second;
        CHECK(d.state == SERVICE_RUNNING && d.pid == 0 && endsWithI(d.binaryPath, L"tcpip.sys") && d.startTypeKnown());
    }

    checkAgreement(L"the quick list has the same services as the full one", [&] {
        const ByName quick = byName(catalog.list(ServiceKinds::Services, ServiceDetail::Basic).items);
        return compareLists(quick, byName(catalog.list(ServiceKinds::Services, ServiceDetail::Full).items), false);
    });
    checkAgreement(L"both kinds together are the services and the drivers", [&] {
        ByName both = byName(catalog.list(ServiceKinds::Services, ServiceDetail::Full).items);
        both.merge(byName(catalog.list(ServiceKinds::Drivers, ServiceDetail::Full).items));
        return compareLists(both, byName(catalog.list(ServiceKinds::Both, ServiceDetail::Full).items), true);
    });
    checkAgreement(L"the list for the whole program is the same", [&] {
        return compareLists(byName(catalog.list(ServiceKinds::Both, ServiceDetail::Full).items),
                            byName(enumServices(true, true)), true);
    });
}

// What is remembered from one listing to the next is what would be found again.
void testRemembering() {
    ServiceCatalog catalog;
    CHECK(catalog.remembered() == 0);
    listed(catalog, ServiceKinds::Both, ServiceDetail::Full);
    CHECK(catalog.remembered() > 0);
    checkAgreement(L"remembered configurations are the ones that a fresh look finds", [&] {
        ServiceCatalog fresh;
        return compareLists(byName(catalog.list(ServiceKinds::Both, ServiceDetail::Full).items),
                            byName(fresh.list(ServiceKinds::Both, ServiceDetail::Full).items), true);
    });
    catalog.clear();
    CHECK(catalog.remembered() == 0);

    // Several threads at once, as the pages of the window program do.
    std::atomic<int> incomplete{0}, different{0};
    const ByName reference = byName(catalog.list(ServiceKinds::Both, ServiceDetail::Full).items);
    catalog.clear();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int round = 0; round < 3; ++round) {
                const ServiceList list = catalog.list(ServiceKinds::Both, ServiceDetail::Full);
                incomplete += list.error != 0;
                const ByName now = byName(list.items);
                int changed = 0;
                for (const auto& [key, s] : reference) {
                    const auto it = now.find(key);
                    changed += it == now.end() || !differences(s, it->second).empty();
                }
                different += changed > 5;   // (a few services may change by themselves)
            }
        });
    for (auto& t : threads)
        t.join();
    CHECK(incomplete == 0 && different == 0);
}

// The service manager's own list of drivers, which is slow, next to ours.
void testDriversAgainstManager() {
    const ScHandle scm = connect(SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE);
    size_t theirs = 0;
    checkAgreement(L"every driver the service manager lists is in the list, with its type and name", [&] {
        std::vector<std::wstring> out;
        const ByName ours = byName(ServiceCatalog().list(ServiceKinds::Drivers, ServiceDetail::Full).items);
        std::vector<BYTE> buf(256 * 1024);
        DWORD resume = 0;
        theirs = 0;
        for (;;) {
            DWORD needed = 0, count = 0;
            const BOOL ok =
                EnumServicesStatusExW(scm.get(), SC_ENUM_PROCESS_INFO, SERVICE_DRIVER, SERVICE_STATE_ALL, buf.data(),
                                      static_cast<DWORD>(buf.size()), &needed, &count, &resume, nullptr);
            if (!ok && GetLastError() != ERROR_MORE_DATA)
                abandon(L"the service manager lists no drivers: " + errorMessage(GetLastError()));
            const auto* e = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
            for (DWORD i = 0; i < count; ++i) {
                ++theirs;
                const std::wstring name = e[i].lpServiceName, display = e[i].lpDisplayName ? e[i].lpDisplayName : L"";
                const auto it = ours.find(toLower(name));
                if (it == ours.end()) {
                    out.push_back(name + L" is missing");
                    continue;
                }
                const ServiceInfo& s = it->second;
                if (s.type != e[i].ServiceStatusProcess.dwServiceType)
                    out.push_back(name +
                                  format(L": type %X, wanted %lX", s.type, e[i].ServiceStatusProcess.dwServiceType));
                // The service manager hands back a reference it cannot resolve as it is, does not trim,
                // and spells a driver without a name in its own way.
                if (s.displayName != display && !display.starts_with(L'@') && trim(display) != s.displayName &&
                    !equalsI(display, s.displayName))
                    out.push_back(name + L": \"" + s.displayName + L"\", wanted \"" + display + L"\"");
            }
            if (ok || count == 0) break;
        }
        return out;
    });
    note(L"the service manager lists %zu drivers", theirs);
    CHECK(theirs > 0);
}

// ---------------------------------------------------------------- the configuration, asked for directly
bool query(std::vector<BYTE>& buf, const std::function<BOOL(BYTE*, DWORD, DWORD*)>& ask) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD needed = 0;
        if (ask(buf.data(), static_cast<DWORD>(buf.size()), &needed)) return true;
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed <= buf.size()) return false;
        buf.resize(needed);
    }
    return false;
}

enum class Compared { Yes, WithoutDescription, NotReadable };
Compared compareWithManager(SC_HANDLE scm, const ServiceInfo& s, std::vector<std::wstring>& out) {
    const ScHandle svc(OpenServiceW(scm, s.name.c_str(), SERVICE_QUERY_CONFIG));
    std::vector<BYTE> buf(8192);
    const auto configuration = [&](BYTE* p, DWORD n, DWORD* needed) {
        return QueryServiceConfigW(svc.get(), reinterpret_cast<QUERY_SERVICE_CONFIGW*>(p), n, needed);
    };
    if (!svc || !query(buf, configuration)) return Compared::NotReadable;
    const auto* c = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(buf.data());
    const auto text = [](const wchar_t* p) {
        return std::wstring(p ? p : L"");
    };
    const std::wstring path = text(c->lpBinaryPathName), account = text(c->lpServiceStartName),
                       group = text(c->lpLoadOrderGroup);
    const DWORD start = c->dwStartType;
    const auto differs = [&](const wchar_t* field, const std::wstring& ours, const std::wstring& theirs) {
        out.push_back(s.name + L": " + field + L" [" + ours + L"], wanted [" + theirs + L"]");
    };

    if (start != s.startType) differs(L"start type", std::to_wstring(s.startType), std::to_wstring(start));
    if (account != s.account) differs(L"account", s.account, account);
    // For drivers the list says what the loader makes of the entry: a driver without a path has a
    // default one, and a relative path starts at the Windows folder.
    const bool byDefault =
        path.empty() && equalsI(s.binaryPath, L"\\SystemRoot\\System32\\drivers\\" + s.name + L".sys");
    const bool filledIn = s.isDriver && (byDefault || s.binaryPath == L"\\SystemRoot\\" + path);
    if (path != s.binaryPath && !filledIn) differs(L"path", s.binaryPath, path);
    // Services in a shared host are grouped by the host's own group instead of the load order.
    if (!containsI(path, L"svchost.exe") && group != s.group) differs(L"group", s.group, group);

    const auto query2 = [&](DWORD level) {
        return query(
            buf, [&](BYTE* p, DWORD n, DWORD* needed) { return QueryServiceConfig2W(svc.get(), level, p, n, needed); });
    };
    const bool described = query2(SERVICE_CONFIG_DESCRIPTION);   // (it fails when the library with the text is missing)
    if (described) {
        const std::wstring description = text(reinterpret_cast<const SERVICE_DESCRIPTIONW*>(buf.data())->lpDescription);
        // (A reference nobody can resolve is shown as nothing, or as the text that comes with it.)
        if (description != s.description && !description.starts_with(L'@'))
            differs(L"description", s.description, description);
    }
    if (!s.isDriver) {
        const bool delayed = query2(SERVICE_CONFIG_DELAYED_AUTO_START_INFO) && start == SERVICE_AUTO_START &&
                             reinterpret_cast<const SERVICE_DELAYED_AUTO_START_INFO*>(buf.data())->fDelayedAutostart;
        const bool triggers = query2(SERVICE_CONFIG_TRIGGER_INFO) &&
                              reinterpret_cast<const SERVICE_TRIGGER_INFO*>(buf.data())->cTriggers > 0;
        if (delayed != s.delayedStart)
            differs(L"delayed start", s.delayedStart ? L"yes" : L"no", delayed ? L"yes" : L"no");
        if (triggers != s.triggerStart)
            differs(L"start on a trigger", s.triggerStart ? L"yes" : L"no", triggers ? L"yes" : L"no");
    }
    return described ? Compared::Yes : Compared::WithoutDescription;
}

void checkConfiguration(ServiceKinds kinds, const wchar_t* what) {
    const ScHandle scm = connect(SC_MANAGER_CONNECT);
    size_t compared = 0, notReadable = 0, notDescribed = 0;
    checkAgreement(std::wstring(L"the configuration of the ") + what + L" is what the service manager says", [&] {
        std::vector<std::wstring> out;
        compared = notReadable = notDescribed = 0;
        for (const auto& s : ServiceCatalog().list(kinds, ServiceDetail::Full).items) {
            const Compared c = compareWithManager(scm.get(), s, out);
            ++(c == Compared::NotReadable ? notReadable : compared);
            notDescribed += c == Compared::WithoutDescription;
        }
        return out;
    });
    expect(compared > notReadable && compared > notDescribed * 2,
           std::wstring(L"most of the ") + what + L" could be compared",
           format(L"%zu compared (%zu of them without the description), %zu not", compared, notDescribed, notReadable));
    if (notDescribed)
        skip(format(L"the description of %zu %s", notDescribed, what),
             L"the service manager cannot find the text either");
    if (notReadable)
        skip(format(L"%zu %s", notReadable, what), L"the service manager does not tell this user their configuration");
}
void testServicesAgainstManager() {
    checkConfiguration(ServiceKinds::Services, L"services");
}
void testDriverConfiguration() {
    checkConfiguration(ServiceKinds::Drivers, L"drivers");
}

void testLeaks() {
    size_t incomplete = 0;
    checkNoHandleLeft(L"listing all services and drivers", 160,
                      [&] { incomplete += listServices(ServiceKinds::Both, ServiceDetail::Full).error != 0; });
    CHECK(incomplete == 0);
}

// ---------------------------------------------------------------- names
void testNames() {
    const struct {
        u32 type;
        bool delayed, trigger;
        const wchar_t* name;
    } starts[] = {
        {SERVICE_BOOT_START, false, false, L"Boot"},
        {SERVICE_SYSTEM_START, false, false, L"System"},
        {SERVICE_AUTO_START, false, false, L"Automatic"},
        {SERVICE_AUTO_START, true, false, L"Automatic (Delayed)"},
        {SERVICE_AUTO_START, false, true, L"Automatic (Trigger)"},
        {SERVICE_AUTO_START, true, true, L"Automatic (Delayed, Trigger)"},
        {SERVICE_DEMAND_START, false, false, L"Manual"},
        {SERVICE_DEMAND_START, true, true, L"Manual (Trigger)"},   // delayed means something for automatic ones only
        {SERVICE_DISABLED, false, false, L"Disabled"},
        {SERVICE_DISABLED, true, true, L"Disabled"},
        {kStartTypeUnknown, false, false, L""},
        {77, false, false, L""},
    };
    for (const auto& s : starts) {
        const std::wstring got = serviceStartTypeName(s.type, s.delayed, s.trigger);
        expect(got == s.name,
               format(L"start type %u%s%s is \"%s\"", s.type, s.delayed ? L", delayed" : L"",
                      s.trigger ? L", trigger" : L"", s.name),
               got);
    }
    const struct {
        u32 type;
        const wchar_t* name;
    } types[] = {
        {SERVICE_WIN32_OWN_PROCESS, L"Own process"},
        {SERVICE_WIN32_SHARE_PROCESS, L"Shared process"},
        {SERVICE_WIN32, L"Own process (split)"},
        {SERVICE_KERNEL_DRIVER, L"Kernel driver"},
        {SERVICE_FILE_SYSTEM_DRIVER, L"File system driver"},
        {SERVICE_USER_SHARE_PROCESS | SERVICE_USERSERVICE_INSTANCE, L"Shared process (user instance)"},
    };
    for (const auto& t : types) {
        const std::wstring got = serviceTypeName(t.type);
        expect(got == t.name, format(L"service type %X is \"%s\"", t.type, t.name), got);
    }
    CHECK(!serviceTypeName(0).empty() && !serviceTypeName(0xFFFFFFFF).empty());
    const auto state = [](DWORD s) {
        return std::wstring(serviceStateName(s));
    };
    CHECK(state(SERVICE_RUNNING) == L"Running" && state(SERVICE_STOPPED) == L"Stopped" &&
          state(SERVICE_PAUSED) == L"Paused");
    CHECK(serviceStateName(0) != nullptr && serviceStateName(99) != nullptr);
}

// ---------------------------------------------------------------- commands that cannot be carried out
void testRefusedCommands() {
    const std::wstring nobody = std::wstring(kPrefix) + L"no_such_service";
    const std::wstring wanted = errorMessage(ERROR_SERVICE_DOES_NOT_EXIST);
    const auto check = [&](const wchar_t* what, const ServiceResult& r) {
        const bool said = r.kind == ServiceResult::Kind::Failed && r.error == ERROR_SERVICE_DOES_NOT_EXIST &&
                          containsI(r.message, wanted);
        expect(!r.ok() && said && r.stopped.empty() && r.stillStopped.empty(),
               std::wstring(what) + L" a service that does not exist fails, and says so", r.message);
    };
    check(L"starting", serviceControl(nobody, ServiceCommand::Start, 1000));
    check(L"stopping", serviceControl(nobody, ServiceCommand::Stop, 1000));
    check(L"restarting", serviceControl(nobody, ServiceCommand::Restart, 1000));
    check(L"pausing", serviceControl(nobody, ServiceCommand::Pause, 1000));
    check(L"continuing", serviceControl(nobody, ServiceCommand::Continue, 1000));
    check(L"changing the start type of", serviceChangeStartType(nobody, SERVICE_DEMAND_START, false));
    const std::wstring message = serviceStart(nobody, 1000);
    expect(containsI(message, wanted), L"the form that gives only the message gives the same", message);

    u32 error = 0;
    CHECK(serviceActiveDependents(nobody, &error).empty() && error == ERROR_SERVICE_DOES_NOT_EXIST);

    // Names that no service can have.
    for (const std::wstring& name :
         {std::wstring(), std::wstring(L"a\\b"), std::wstring(L"a/b"), std::wstring(5000, L'x')}) {
        const ServiceResult r = serviceControl(name, ServiceCommand::Start, 1000);
        expect(!r.ok() && !r.message.empty(), L"a name that no service can have fails", r.message);
    }

    // What Windows cannot do without is known by name, however it is spelled.
    CHECK(!serviceRefusal(L"RpcSs").empty() && !serviceRefusal(L"rpcss").empty() &&
          !serviceRefusal(L"DcomLaunch").empty());
    CHECK(serviceRefusal(nobody).empty() && serviceRefusal(L"Spooler").empty() && serviceRefusal(L"").empty());
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(
        argc, argv, L"services_test",
        {{L"names", L"start types, service types and states in words", testNames},
         {L"lists", L"services, drivers, both; quick and full", testLists},
         {L"remembering", L"what is kept from one listing to the next", testRemembering},
         {L"drivers", L"the service manager's own list of drivers", testDriversAgainstManager},
         {L"services-config", L"the configuration of every service, asked for directly", testServicesAgainstManager},
         {L"drivers-config", L"the configuration of every driver, asked for directly", testDriverConfiguration},
         {L"refused", L"commands that cannot be carried out", testRefusedCommands},
         {L"leaks", L"listing many times", testLeaks}});
}
