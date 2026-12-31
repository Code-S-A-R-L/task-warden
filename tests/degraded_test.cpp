// Tests for the core on a damaged Windows: every optional library (see CMakeLists.txt) counts as
// broken, and each part of the core is asked for what it does. It has to say that it cannot, or do
// it another way. What it must not do is call into the broken library: that ends in an exception,
// which would end the program.
//
// This works because the test programs load those libraries the way Task Warden does, when they are
// first used. Once blocked they stay blocked, so everything here runs in a program of its own.
#include "harness.h"

#include "core/counters.h"
#include "core/fileinfo.h"
#include "core/netconn.h"
#include "core/procdetail.h"
#include "core/rescue_console.h"
#include "core/services.h"
#include "core/startup.h"
#include "hooks/core_faults.h"

using namespace tests;

namespace {

const wchar_t* const kOptional[] = {L"pdh.dll",      L"iphlpapi.dll", L"ws2_32.dll",          L"dnsapi.dll",
                                    L"shell32.dll",  L"shlwapi.dll",  L"ole32.dll",           L"oleaut32.dll",
                                    L"wintrust.dll", L"crypt32.dll",  L"bcrypt.dll",          L"setupapi.dll",
                                    L"wlanapi.dll",  L"rstrtmgr.dll", L"dbghelp.dll",         L"dwmapi.dll",
                                    L"tdh.dll",      L"version.dll",  L"uiautomationcore.dll"};

bool g_blocked = false;
void blockLibraries() {
    if (!g_blocked) hooks::blockDll(L"*");
    g_blocked = true;
}

// Runs something and gives back the code of the exception it ended in, 0 for none. (The exceptions of
// C++ go on to whoever expects them.)
DWORD faultOf(const std::function<void()>& call) {
    __try {
        call();
        return 0;
    } __except (GetExceptionCode() == 0xE06D7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

// `call` is to survive, and to return true: that is, to have failed in an orderly way.
void degrades(const wchar_t* what, const std::function<bool()>& call,
              const std::source_location& at = std::source_location::current()) {
    blockLibraries();
    bool orderly = false;
    const DWORD fault = faultOf([&] { orderly = call(); });
    // 0xC06D007E and 0xC06D007F are what the delay-load helper raises: no such library, no such function.
    expect(!fault && orderly, what,
           fault ? format(L"exception 0x%08lX", fault) : std::wstring(orderly ? L"" : L"not what was expected"), at);
}

// ---------------------------------------------------------------- the answer everything else goes by
void testAvailability() {
    if (!g_blocked) {
        // Essentials-only mode says no to all of them for as long as it lasts.
        CHECK(haveDll(L"version.dll") && haveDll(L"VERSION.DLL"));
        setEssentialsOnly(true);
        CHECK(essentialsOnly() && !haveDll(L"version.dll") && haveDll(L"user32.dll") && haveDll(L"advapi32.dll"));
        setEssentialsOnly(false);
        CHECK(!essentialsOnly() && haveDll(L"version.dll"));
    } else {
        skip(L"essentials-only mode", L"the libraries are blocked already; name this case first");
    }
    CHECK(!haveDll(L"TaskWardenTest_no_such_library.dll"));
    blockLibraries();
    for (const wchar_t* dll : kOptional)
        expect(!haveDll(dll), std::wstring(dll) + L" counts as broken");
    for (const wchar_t* dll : {L"user32.dll", L"gdi32.dll", L"advapi32.dll"})
        expect(haveDll(dll), std::wstring(dll) + L" does not: the program is built on it");
}

void testCounters() {
    degrades(L"no list of counter objects", [] { return pdhEnumObjects().empty() && pdhEnumObjects(true).empty(); });
    degrades(L"no counters of an object", [] {
        std::vector<std::wstring> counters{L"stale"}, instances{L"stale"};
        return !pdhEnumObjectItems(L"Memory", counters, instances) && counters.empty() && instances.empty();
    });
    degrades(L"a counter path can still be written down", [] {
        return pdhMakePath(L"Process", L"a", L"b") == L"\\Process(a)\\b" &&
               pdhMakePath(L"Memory", L"", L"b") == L"\\Memory\\b";
    });
    degrades(L"... but not taken apart or explained", [] {
        std::wstring o, i, c;
        return !pdhParsePath(L"\\Memory\\Available MBytes", o, i, c) && o.empty() && c.empty() &&
               pdhExplain(L"\\Memory\\Available MBytes").empty();
    });
    degrades(L"a set of counters stays empty, and says why", [] {
        CounterSet set;
        std::wstring error;
        double v = 0;
        return set.add(L"\\Memory\\Available MBytes", &error) == -1 && !error.empty() && set.size() == 0 &&
               set.collect() && !set.value(0, v);
    });
}

void testNetwork() {
    degrades(L"no connections, with an error", [] {
        u32 error = 0;
        return enumConnections(&error).empty() && error != 0;
    });
    Connection c;
    c.proto = Connection::TCP6;
    c.state = 5;
    c.localAddr[15] = c.remoteAddr[15] = 1;
    degrades(L"addresses can still be written out",
             [&] { return connLocalAddress(c) == L"[::1]" && connRemoteAddress(c) == L"[::1]"; });
    c.proto = Connection::TCP4;
    degrades(L"closing a connection is refused", [&] {
        const CloseOutcome r = closeConnection(c);
        return r.result != CloseResult::Closed && !r.message.empty();
    });
    degrades(L"addresses have no names, however many are asked for", [] {
        DnsCache names;
        size_t named = 0;
        for (int round = 0; round < 3; ++round) {
            for (int i = 1; i < 200; ++i) {
                const u8 field[16] = {198, 51, 100, static_cast<u8>(i)};
                named += !names.find(IpAddr::from(field, false)).name.empty();
            }
            Sleep(100);   // the look-ups are made on other threads
        }
        return named == 0;
    });
}

void testServices() {
    degrades(L"services are still listed", [] {
        const ServiceList list = listServices(ServiceKinds::Both, ServiceDetail::Full);
        return list.error == 0 && !list.items.empty();
    });
}

void testFiles() {
    const std::wstring program = windowsDir() + L"\\System32\\cmd.exe";
    degrades(L"no version resource", [&] {
        VersionInfo v;
        return !readVersionInfo(program, v) && v.company.empty();
    });
    degrades(L"a signature cannot be checked, and is not taken for valid", [&] {
        const SignatureInfo s = verifySignature(program);
        return s.state == SignState::Error && s.signer.empty();
    });
    degrades(L"no hash", [&] {
        std::wstring hex = L"stale";
        return !sha256File(program, hex) && hex.empty();
    });
    degrades(L"an icon is still found, and one for programs without", [&] {
        IconPixels px;
        return loadFileIcon(program, 32, px) && px.w == 32 && loadDefaultAppIcon(32, px) && px.w == 32;
    });
    degrades(L"no logo of a package that is not there", [] {
        PackageLogo logo;
        return !loadPackageLogo(L"No.Such.Package_1.0.0.0_x64__0000000000000", L"", 32, logo);
    });
}

void testStartup() {
    const RegPath run = (Sandbox::get(), reg::userKey(L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"));
    if (reg::writeString(run, L"TaskWardenTest_entry", L"cmd.exe /c rem nothing") != ERROR_SUCCESS)
        abandon(L"cannot write into the sandbox");
    degrades(L"what is in the registry is still listed, and can be switched", [] {
        const auto items = enumStartupItems();
        return items.size() == 1 && items[0].valueName == L"TaskWardenTest_entry" &&
               setStartupEnabled(items[0], false).empty() && !enumStartupItems()[0].enabled;
    });
    degrades(L"no scheduled tasks", [] { return enumAllScheduledTasks().empty(); });
}

void testProcess() {
    const TempFolder folder(L"degraded");
    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const ProcRef self(GetCurrentProcessId(), fileTimeToU64(created));
    degrades(L"modules and environment of a process", [&] {
        std::vector<ModuleInfo> modules;
        std::vector<EnvVar> environment;
        std::wstring current;
        return enumModules(self, modules).ok() && !modules.empty() &&
               readEnvironment(self, environment, current).ok() && !environment.empty();
    });
    degrades(L"its token, priorities and windows", [&] {
        TokenInfo token;
        ProcessExtra extra;
        std::vector<WindowInfo> windows;
        return readToken(self, token).ok() && !token.userSid.empty() && readProcessExtra(self, extra).ok() &&
               enumProcessWindows(self, windows).ok();
    });
    degrades(L"its handles", [&] {
        HandleQuery q;
        q.pid = self.pid;
        std::vector<HandleInfo> handles;
        return enumHandles(q, handles).ok() && !handles.empty();
    });
    writeFile(folder.file(L"open.txt"), "held open by this program");
    const Handle open(
        CreateFileW(folder.file(L"open.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    degrades(L"who has a file open is found out without the Restart Manager", [&] {
        std::vector<LockingProcess> lockers;
        const InspectResult r = findLockingProcesses(folder.file(L"open.txt"), lockers);
        return r.ok() &&
               std::any_of(lockers.begin(), lockers.end(), [&](const LockingProcess& l) { return l.pid == self.pid; });
    });
    degrades(L"a dump is refused, and says why", [&] {
        return !createProcessDump(self, folder.file(L"dump.dmp"), false).empty() &&
               !fileExists(folder.file(L"dump.dmp"));
    });
    degrades(L"the processes of the computer can be sampled", [&] {
        Sampler sampler;
        const auto snapshot = sampler.sampleOnce(200);
        return snapshot && snapshot->procs.size() > 3 && snapshot->find(self.pid);
    });
}

// The way of the rescue console to end a process, which stands on nothing but the kernel. The only
// process it is asked to end is one that is started here.
void testRescue() {
    blockLibraries();
    wchar_t said[256];
    const auto end = [&](u32 pid, bool dryRun) {
        wcscpy_s(said, L"stale");
        return rescueEnd(pid, false, dryRun, said, _countof(said));
    };
    expect(end(kNoSuchPid, false) == kRescueNoProcess && *said, L"a process that does not exist: there is none", said);
    expect(end(GetCurrentProcessId(), false) == kRescueVital && *said, L"this program itself is left alone", said);
    Child child;
    child.start(windowsDir() + L"\\System32\\cmd.exe", L"/d /k rem");   // waits for input that never comes
    expect(end(child.pid(), true) == kRescueEnded && wcsstr(said, L"cmd.exe") && child.running(),
           L"a dry run says what would happen, and nothing does", said);
    // The sentence is cut to the room there is for it, and nobody has to want it.
    wchar_t brief[] = L"xxxxxxxx";
    CHECK(rescueEnd(child.pid(), false, true, brief, 4) == kRescueEnded && wcslen(brief) == 3 &&
          !wcscmp(brief + 4, L"xxxx"));
    CHECK(rescueEnd(child.pid(), false, true, brief, 1) == kRescueEnded && !*brief &&
          rescueEnd(child.pid(), true, true, nullptr, 0) == kRescueEnded);
    expect(end(child.pid(), false) == kRescueEnded && child.waitForEnd(5000), L"the process is ended", said);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"degraded_test",
                    {{L"availability", L"which libraries can be used", testAvailability},
                     {L"counters", L"without the performance library", testCounters},
                     {L"network", L"without the network libraries", testNetwork},
                     {L"services", L"without the libraries that resolve texts", testServices},
                     {L"files", L"without version, cryptography and shell libraries", testFiles},
                     {L"startup", L"without COM and the shell", testStartup},
                     {L"process", L"without the Restart Manager, the debug library and COM", testProcess},
                     {L"rescue", L"what the rescue console does to a process", testRescue}});
}
