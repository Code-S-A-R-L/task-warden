// Tests for core/counters: browsing the performance counters, building and splitting counter paths,
// sampling a set of them, and - left out by default - a comparison with typeperf.
//
// Windows names its counters in the language it runs in, so nothing here looks for an English name
// in a list: localName() translates. Paths given to CounterSet may be English on every Windows.
#include "harness.h"

#include "core/counters.h"
#include "core/counters_engine.h"
#include "core/counters_series.h"

#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <cmath>

using namespace tests;

namespace {

bool contains(const std::vector<std::wstring>& v, const std::wstring& s) {
    return std::any_of(v.begin(), v.end(), [&](const std::wstring& x) { return equalsI(x, s); });
}
bool sortedNatural(const std::vector<std::wstring>& v, size_t from = 0) {
    for (size_t i = from + 1; i < v.size(); ++i)
        if (compareI(v[i - 1], v[i]) > 0) return false;
    return true;
}
bool uniqueI(const std::vector<std::wstring>& v) {
    std::unordered_set<std::wstring> seen;
    return std::all_of(v.begin(), v.end(), [&](const std::wstring& s) { return seen.insert(toLower(s)).second; });
}
std::wstring preview(const std::vector<std::wstring>& v, size_t n) {
    std::wstring out;
    for (size_t i = 0; i < v.size() && i < n; ++i)
        out += (i ? L" | " : L"") + v[i];
    if (v.size() > n) out += L" | ...";
    return out;
}

// The English name of every counter and object, by number: a list of "number, name" pairs.
const std::vector<std::pair<DWORD, std::wstring>>& englishNames() {
    static const std::vector<std::pair<DWORD, std::wstring>> names = [] {
        std::vector<std::pair<DWORD, std::wstring>> out;
        std::vector<wchar_t> block(512 * 1024);
        DWORD bytes = 0;
        LSTATUS rc = ERROR_MORE_DATA;
        while (rc == ERROR_MORE_DATA && block.size() < (64u << 20)) {
            block.resize(block.size() * 2);
            bytes = static_cast<DWORD>((block.size() - 2) * sizeof(wchar_t));
            rc = RegQueryValueExW(HKEY_PERFORMANCE_DATA, L"Counter 009", nullptr, nullptr,
                                  reinterpret_cast<BYTE*>(block.data()), &bytes);
        }
        RegCloseKey(HKEY_PERFORMANCE_DATA);
        if (rc != ERROR_SUCCESS) return out;
        block[bytes / sizeof(wchar_t)] = block[bytes / sizeof(wchar_t) + 1] = 0;
        for (const wchar_t* p = block.data(); *p;) {
            const DWORD number = wcstoul(p, nullptr, 10);
            p += wcslen(p) + 1;
            out.emplace_back(number, p);
            p += wcslen(p) + 1;
        }
        return out;
    }();
    return names;
}

// What an object or a counter is called on this Windows. Nothing when it has no such name.
std::optional<std::wstring> localName(const wchar_t* english) {
    for (const auto& [number, name] : englishNames()) {
        if (!equalsI(name, english)) continue;
        wchar_t local[PDH_MAX_COUNTER_NAME] = L"";
        DWORD size = _countof(local);
        if (PdhLookupPerfNameByIndexW(nullptr, number, local, &size) == ERROR_SUCCESS && local[0])
            return std::wstring(local);
    }
    return std::nullopt;
}

// ---------------------------------------------------------------- browsing
void testObjects() {
    double t0 = monotonicSeconds();
    const auto objects = pdhEnumObjects();
    const double first = monotonicSeconds() - t0;
    t0 = monotonicSeconds();
    const auto again = pdhEnumObjects();
    const double cached = monotonicSeconds() - t0;
    t0 = monotonicSeconds();
    const auto refreshed = pdhEnumObjects(true);
    const double refresh = monotonicSeconds() - t0;
    note(L"%zu objects; first call %.0f ms, cached call %.3f ms, refresh %.0f ms (%zu objects)", objects.size(),
         first * 1000, cached * 1000, refresh * 1000, refreshed.size());
    note(L"first: %s", preview(objects, 6).c_str());
    CHECK(!objects.empty() && again == objects);
    CHECK(sortedNatural(objects) && uniqueI(objects));
    size_t unbalanced = 0;   // pdhParsePath relies on object names having balanced parentheses
    for (const auto& o : objects)
        unbalanced += std::count(o.begin(), o.end(), L'(') != std::count(o.begin(), o.end(), L')');
    CHECK(unbalanced == 0);
    // The objects that belong to Windows itself.
    for (const wchar_t* name : {L"Processor Information", L"Memory", L"Process", L"System"}) {
        const auto local = localName(name);
        if (!local)
            skip(std::wstring(L"the object \"") + name + L"\"", L"this Windows has no name for it");
        else
            expect(contains(objects, *local) && contains(refreshed, *local),
                   std::wstring(L"the object \"") + name + L"\" is listed, also after a refresh", *local);
    }
}

void testItems() {
    std::vector<std::wstring> counters, instances;
    const auto objects = pdhEnumObjects();
    for (const wchar_t* name :
         {L"Processor Information", L"Memory", L"Process", L"PhysicalDisk", L"Network Interface", L"GPU Engine"}) {
        const auto local = localName(name);
        if (!local || !contains(objects, *local)) {
            skip(std::wstring(L"the counters of \"") + name + L"\"", L"this machine has no such object");
            continue;
        }
        if (!expect(pdhEnumObjectItems(*local, counters, instances),
                    std::wstring(L"\"") + name + L"\" can be opened up", *local))
            continue;
        note(L"%s: %zu counters (%s), %zu instances (%s)", local->c_str(), counters.size(),
             preview(counters, 3).c_str(), instances.size(), preview(instances, 3).c_str());
        CHECK(!counters.empty() && sortedNatural(counters) && uniqueI(counters));
        const bool hasTotal = contains(instances, L"_Total");
        // the total comes first
        CHECK(uniqueI(instances) && (!hasTotal || equalsI(instances[0], L"_Total")) &&
              sortedNatural(instances, hasTotal ? 1 : 0));
    }
    const auto memory = localName(L"Memory"), available = localName(L"Available MBytes");
    if (memory && available)
        CHECK(pdhEnumObjectItems(*memory, counters, instances) && instances.empty() && contains(counters, *available));
    else
        skip(L"an object without instances", L"no local name for it");

    counters.assign(1, L"stale");
    instances.assign(1, L"stale");
    CHECK(!pdhEnumObjectItems(L"No Such Object 12345", counters, instances) && counters.empty() && instances.empty());
    CHECK(!pdhEnumObjectItems(L"", counters, instances));
    CHECK(!pdhEnumObjectItems(std::wstring(5000, L'x'), counters, instances) &&
          !pdhEnumObjectItems(L"Memory\\Available MBytes", counters, instances));
}

// A process that has just started shows up in the list of instances, with counters of its own, and
// leaves the list when it ends - without anybody asking for a refresh.
void testFreshness() {
    const auto process = localName(L"Process");
    if (!process) {
        skip(L"the list of processes follows what runs", L"no local name for the object \"Process\"");
        return;
    }
    // Under a name of its own, so that no other process can be taken for it.
    const TempFolder folder(L"counters");
    const std::wstring name = kPrefix + format(L"%lu", GetCurrentProcessId()), program = folder.file(name + L".exe");
    writeFile(program, readFile(exePath()));
    Child child;
    child.start(program, L"child");

    std::vector<std::wstring> counters, instances;
    const auto listed = [&] {
        pdhEnumObjectItems(*process, counters, instances);
        return std::find_if(instances.begin(), instances.end(),
                            [&](const std::wstring& i) { return startsWithI(i, name); });
    };
    const bool appeared = eventually([&] { return listed() != instances.end(); });
    CHECK(appeared);
    if (appeared) {
        // A counter whose right answer is known: the process id.
        CounterSet set;
        std::wstring error;
        const int id = set.add(L"\\Process(" + *listed() + L")\\ID Process", &error);
        double value = 0;
        expect(id >= 0 && set.collect() && set.value(id, value) && value == child.pid(),
               L"its \"ID Process\" counter gives its process id",
               error.empty() ? format(L"%.0f, process %u", value, child.pid()) : error);
    }
    child.end();
    CHECK(eventually([&] { return listed() == instances.end(); }));
}

// ---------------------------------------------------------------- paths
bool roundTrips(const std::wstring& object, const std::wstring& instance, const std::wstring& counter,
                std::wstring& path) {
    path = pdhMakePath(object, instance, counter);
    std::wstring o, i, c;
    return !path.empty() && pdhParsePath(path, o, i, c) && o == object && i == instance && c == counter;
}

void testPaths() {
    CHECK(pdhMakePath(L"Memory", L"", L"Available MBytes") == L"\\Memory\\Available MBytes");
    CHECK(pdhMakePath(L"Processor Information", L"_Total", L"% Processor Time") ==
          L"\\Processor Information(_Total)\\% Processor Time");
    CHECK(pdhMakePath(L"", L"x", L"y").empty() && pdhMakePath(L"x", L"y", L"").empty());

    const struct {
        const wchar_t *object, *instance, *counter;
    } cases[] = {
        {L"Memory", L"", L"Available MBytes"},
        {L"System", L"", L"Processes"},
        {L"Processor Information", L"0,_Total", L"% Processor Time"},
        {L"Process", L"svchost", L"% Processor Time"},
        {L"Process", L"svchost#3", L"IO Read Bytes/sec"},
        {L"Process", L"svchost#0", L"IO Read Bytes/sec"},
        {L"Process", L"Code - Insiders", L"Working Set - Private"},
        {L"Process", L"C# Compiler", L"% Processor Time"},
        {L"Process", L"build#1b", L"% Processor Time"},
        {L"Process", L"setup (1)", L"% Processor Time"},
        {L"Process", L"app (x86) (2)#4", L"% Processor Time"},
        {L"Process", L"a/b", L"IO Data Bytes/sec"},
        {L"Thread", L"Idle/0", L"% Processor Time"},
        {L"Thread", L"svchost/12#3", L"Context Switches/sec"},
        {L"GPU Engine", L"pid_1234_luid_0x00000000_0x0000D4BD_phys_0_eng_0_engtype_3D", L"Utilization Percentage"},
        {L"GPU Engine", L"pid_4_luid_0x00000000_0x0001A2B3_phys_0_eng_12_engtype_Video Decode",
         L"Utilization Percentage"},
        {L"Network Interface", L"Intel[R] Wi-Fi 6E AX211 160MHz", L"Bytes Total/sec"},
        {L"PhysicalDisk", L"0 C: D:", L"Avg. Disk sec/Read"},
        {L"LogicalDisk", L"C:\\mount\\data", L"% Free Space"},
        {L"LogicalDisk", L"HarddiskVolume3", L"Free Megabytes"},
        {L"WF (System.Workflow) 4.0.0.0", L"", L"Workflows Created/sec"},
        {L"WF (System.Workflow) 4.0.0.0", L"host (1)", L"Workflows Created/sec"},
        {L".NET CLR Memory", L"_Global_", L"# Bytes in all Heaps"},
        {L"Hyper-V Hypervisor Logical Processor", L"Hv LP 0", L"% Total Run Time"},
    };
    for (const auto& c : cases) {
        std::wstring path;
        const bool same = roundTrips(c.object, c.instance, c.counter, path);
        expect(same, format(L"a path of [%s] (%s) [%s] splits into the same parts", c.object, c.instance, c.counter),
               path);
    }

    std::wstring o, i, c;
    CHECK(pdhParsePath(L"\\\\SOMEPC\\Processor Information(0,3)\\% Processor Time", o, i, c) &&
          o == L"Processor Information" && i == L"0,3" && c == L"% Processor Time");
    CHECK(pdhParsePath(L"\\\\SOMEPC\\Memory\\Available MBytes", o, i, c) && o == L"Memory" && i.empty() &&
          c == L"Available MBytes");
}

// Paths are typed by people and read back from a settings file.
void testMalformedPaths() {
    std::wstring o, i, c;
    for (const wchar_t* bad :
         {L"", L"Memory", L"\\Memory", L"Memory\\Available MBytes", L"\\Process(svchost\\% Processor Time",
          L"no path at all", L"\\", L"\\\\", L"\\\\\\", L"\\Proc)ess(\\% Processor Time"}) {
        o = i = c = L"stale";
        const bool refused = !pdhParsePath(bad, o, i, c) && o.empty() && i.empty() && c.empty();
        expect(refused, std::wstring(L"\"") + bad + L"\" is refused, and nothing is left in the results",
               o + L" | " + i + L" | " + c);
    }
    // Whatever else is thrown at it: refused with empty parts, or an object with balanced parentheses
    // and a counter, none of them longer than the path.
    Random random(6);
    const wchar_t pieces[] = L"\\\\\\\\(()))##//**%%ab 01,_\t\x01\xFFFD";
    int accepted = 0;
    std::wstring worst;
    for (int round = 0; round < 5000; ++round) {
        std::wstring path = round % 2 ? L"\\" : L"";
        const u32 length = round % 100 ? random.below(40) : 3000 + random.below(3000);
        for (u32 k = 0; k < length; ++k)
            path += pieces[random.below(_countof(pieces) - 1)];
        o = i = c = L"stale";
        const bool ok = pdhParsePath(path, o, i, c);
        accepted += ok;
        const bool sane = ok ? !o.empty() && !c.empty() &&
                                   std::count(o.begin(), o.end(), L'(') == std::count(o.begin(), o.end(), L')') &&
                                   o.size() + i.size() + c.size() < path.size() + 16
                             : o.empty() && i.empty() && c.empty();
        if (!sane && worst.empty()) worst = path + L" -> " + o + L" | " + i + L" | " + c;
    }
    note(L"%d of 5000 strings made of path characters were taken for paths", accepted);
    expect(worst.empty(), L"strings made of path characters are refused, or split into parts that make sense", worst);
}

// Every object and instance there is on this machine.
void testNamespace() {
    size_t objects = 0, closed = 0, paths = 0, failures = 0;
    std::vector<std::wstring> counters, instances;
    CounterSet set;
    size_t added = 0, refused = 0;
    for (const auto& object : pdhEnumObjects()) {
        // (without asking every provider again for each object)
        if (!pdhEnumObjectItems(object, counters, instances, nullptr, false) || counters.empty()) {
            ++closed;
            continue;
        }
        ++objects;
        if (instances.empty()) instances.emplace_back();
        // First and last counter: the ones most likely to carry odd punctuation sort to the ends.
        for (const std::wstring* counter : {&counters.front(), &counters.back()})
            for (const auto& instance : instances) {
                ++paths;
                std::wstring path;
                if (!roundTrips(object, instance, *counter, path) && ++failures <= 12)
                    note(L"no round trip: [%s] (%s) [%s] -> %s", object.c_str(), instance.c_str(), counter->c_str(),
                         path.c_str());
            }
        // Windows itself must take such a path too.
        std::wstring error;
        if (set.add(pdhMakePath(object, instances.front(), counters.front()), &error) >= 0)
            ++added;
        else if (++refused <= 5)
            note(L"not accepted: [%s] (%s): %s", object.c_str(), instances.front().c_str(), error.c_str());
    }
    note(L"%zu objects, %zu that cannot be opened up, %zu paths; %zu of them added to a set, %zu refused", objects,
         closed, paths, added, refused);
    CHECK(paths > 0 && failures == 0);
    CHECK(added > 0 && refused * 20 <= added);   // (an instance can be gone by the time it is added)
}

void testExplain() {
    for (const wchar_t* path : {L"\\Processor Information(_Total)\\% Processor Time", L"\\Memory\\Available MBytes",
                                L"\\System\\Processes"}) {
        const std::wstring text = pdhExplain(path);
        expect(!text.empty(), std::wstring(path) + L" is explained", text);
    }
    CHECK(pdhExplain(L"\\No Such Object\\No Counter").empty() && pdhExplain(L"").empty() &&
          pdhExplain(L"complete nonsense").empty());
}

// ---------------------------------------------------------------- CounterSet
void testCounterSet() {
    CounterSet set;
    CHECK(set.size() == 0);
    CHECK(set.collect());   // nothing to sample is not a failure
    double v = -1;
    CHECK(!set.value(0, v) && !set.value(-1, v));

    std::wstring error = L"stale";
    const int cpu = set.add(L"\\Processor Information(_Total)\\% Processor Time", &error);
    CHECK(cpu >= 0 && error.empty());
    const int memory = set.add(L"\\Memory\\Available MBytes");
    const int processes = set.add(L"\\System\\Processes", &error);
    CHECK(memory > cpu && processes > memory && set.size() == 3);

    CHECK(set.collect() && set.interval() == 0);
    CHECK(set.value(memory, v) && v > 0);   // a level is known after one sample
    CHECK(set.value(processes, v) && v >= 3);
    CHECK(!set.value(cpu, v) && set.read(cpu).missed == 1 && !set.read(cpu).why.ok());   // a rate takes two
    CHECK(eventually([&] { return set.collect() && set.value(cpu, v); }));
    CHECK(v >= 0 && v <= 100.5 && set.interval() > 0 && set.read(cpu).valid && set.read(cpu).missed == 0);

    // Ids: a removed one is dead, the others go on, and none is ever given out again.
    set.remove(memory);
    set.remove(memory);
    set.remove(-5);
    set.remove(12345);
    CHECK(set.size() == 2 && !set.value(memory, v));
    const int next = set.add(L"\\Memory\\Committed Bytes", &error);
    CHECK(next > processes);
    CHECK(set.collect() && set.value(next, v) && v > 0 && set.value(processes, v) && !set.value(memory, v));
    set.clear();
    CHECK(set.size() == 0 && set.collect());
    CHECK(!set.value(cpu, v) && !set.value(processes, v) && !set.value(next, v));
    const int later = set.add(L"\\System\\Threads", &error);
    CHECK(later > next && set.collect() && set.value(later, v) && v > 10);

    // One counter for all instances: this process is among them, with its process id.
    const int all = set.addAll(L"\\Process(*)\\ID Process", &error);
    size_t instances = 0, us = 0;
    CHECK(all > later && set.collect() && set.values(all, [&](std::wstring_view, double id) {
        ++instances;
        us += id == GetCurrentProcessId();
    }));
    expect(us == 1 && instances >= 3, L"every process has its id, this one too",
           format(L"%zu instances, this process %zu times; ", instances, us) + error);
    CHECK(!set.values(later, [](std::wstring_view, double) {}));   // (one that was not added for all)
}

void testRefusedCounters() {
    CounterSet set;
    std::wstring error;
    // (The last one names another computer: sampling it would log on there.)
    for (const wchar_t* path :
         {L"\\No Such Object\\Counter", L"\\Memory\\No Such Counter", L"\\Process(*)\\% Processor Time",
          L"complete nonsense", L"", L"\\", L"Memory\\Available MBytes",
          L"\\\\taskwarden-no-such-host\\Memory\\Available MBytes"}) {
        error.clear();
        const int id = set.add(path, &error);
        expect(id == -1 && !error.empty() && set.size() == 0,
               std::wstring(L"\"") + path + L"\" is refused, with a reason",
               format(L"id %d, \"%s\"", id, error.c_str()));
        if (id >= 0) set.remove(id);
    }
    CHECK(set.add(L"\\No Such Object\\Counter") == -1);   // the reason is optional
    CHECK(set.add(L"\\Process(*)\\% Processor Time", &error) == -1 && containsI(error, L"wildcard"));

    // An instance that does not exist may be taken - it could come later - but then it has no value.
    const int absent = set.add(L"\\Processor Information(no-such-instance)\\% Processor Time", &error);
    double v = -1;
    if (absent >= 0) {
        set.collect();
        const bool first = set.value(absent, v);
        set.collect();
        // (a rate has none after the first one in any case)
        CHECK(!first && !set.value(absent, v) && !set.read(absent).dead());
        set.collect();
        const CounterSet::Reading r = set.read(absent);
        expect(!r.valid && r.dead() && !r.why.ok() && !r.why.text().empty(),
               L"after three samples without a value it counts as gone, and the reason is given",
               format(L"%u missed: ", r.missed) + r.why.text());
    } else {
        CHECK(!error.empty());
    }

    // This computer may be named in a path: that is no other one.
    wchar_t own[256] = L"";
    DWORD length = _countof(own);
    if (!GetComputerNameExW(ComputerNameNetBIOS, own, &length))
        abandon(L"this computer has no name: " + errorMessage(GetLastError()));
    for (const std::wstring& name : {std::wstring(own), toLower(own)}) {
        CounterSet here;
        const int id = here.add(L"\\\\" + name + L"\\Memory\\Available MBytes", &error);
        expect(id >= 0 && here.collect() && here.value(id, v) && v > 0, L"a counter of this computer by its name",
               error);
    }
}

// ---------------------------------------------------------------- the values of one counter over time
void testSeries() {
    constexpr double nothing = std::numeric_limits<double>::quiet_NaN();
    CounterSeries s;
    CHECK(s.size() == 0 && !s.any() && std::isnan(s.last()) && std::isnan(s.average()) && std::isnan(s.least()) &&
          std::isnan(s.most()));
    CHECK(s.peakSince(0) == 0 && s.firstSince(5) == 0 && s.missed() == 0);
    // A counter that never had a value.
    for (int i = 0; i < 3; ++i)
        s.add(i, i == 1 ? std::numeric_limits<double>::infinity() : nothing);
    CHECK(s.size() == 3 && !s.any() && s.missed() == 3 && std::isnan(s.last()) && std::isnan(s.average()) &&
          s.peakSince(0) == 0);
    s.add(3, -5);
    s.add(4, 7);
    CHECK(s.any() && s.missed() == 0 && s.last() == 7 && s.average() == 1 && s.least() == -5 && s.most() == 7);
    s.add(5, nothing);
    // the latest is that there is none
    CHECK(s.missed() == 1 && std::isnan(s.last()) && s.average() == 1 && s.peakSince(0) == 7 && s.peakSince(5) == 0);

    // More than are kept: the oldest go, the sums go on.
    CounterSeries many;
    constexpr size_t kMost = CounterSeries::kMostSamples, kMore = 100;
    constexpr double kLast = kMost + kMore - 1;
    for (size_t i = 0; i < kMost + kMore; ++i)
        many.add(static_cast<double>(i), static_cast<double>(i));
    CHECK(many.size() == kMost && many[0].at == kMore && many[kMost - 1].at == kLast && many.last() == kLast);
    CHECK(many.least() == 0 && many.most() == kLast && std::abs(many.average() - kLast / 2) < 1e-6);
    CHECK(many.firstSince(0) == 0 && many.firstSince(kMore) == 0 && many.firstSince(kMore + 50.5) == 51 &&
          many.firstSince(kLast) == kMost - 1 && many.firstSince(1e9) == kMost);
    CHECK(many.peakSince(7000) == kLast && many.peakSince(1e9) == 0);
}

// ---------------------------------------------------------------- the thread that samples for the Counters page
// What the engine has told, from its own thread.
struct Told {
    std::mutex mu;   // for both
    std::vector<CounterEngine::Added> added;
    std::vector<CounterEngine::Sample> samples;

    size_t count() {
        std::lock_guard lk(mu);
        return samples.size();
    }
    std::optional<CounterEngine::Added> answer(CounterId id) {
        std::lock_guard lk(mu);
        for (const CounterEngine::Added& a : added)
            if (a.id == id) return a;
        return {};
    }
    std::optional<double> latest(CounterId id) {   // nothing: the latest sample does not have that counter
        std::lock_guard lk(mu);
        if (samples.empty()) return {};
        for (const auto& [which, value] : samples.back().values)
            if (which == id) return value;
        return {};
    }
    std::wstring silence(CounterId id) {   // why the latest sample says it has no value
        std::lock_guard lk(mu);
        if (samples.empty()) return {};
        for (const auto& [which, why] : samples.back().silent)
            if (which == id) return why;
        return {};
    }
};

void testEngine() {
    const auto told = std::make_shared<Told>();
    CounterEngine::Callbacks callbacks;
    callbacks.onSample = [told](CounterEngine::Sample s) {
        std::lock_guard lk(told->mu);
        told->samples.push_back(std::move(s));
    };
    callbacks.onAdded = [told](CounterEngine::Added a) {
        std::lock_guard lk(told->mu);
        told->added.push_back(std::move(a));
    };
    CounterEngine engine(std::move(callbacks));
    engine.setInterval(1);
    CHECK(engine.interval() == CounterEngine::kFastestMs);
    // What is asked for before it runs waits. One that is removed before it was added is no harm.
    engine.remove(1);
    engine.add(1, L"\\Memory\\Available MBytes");
    engine.add(2, L"complete nonsense");
    engine.add(3, L"\\System\\Processes");
    engine.remove(3);
    Sleep(300);
    CHECK(told->count() == 0 && !told->answer(1));
    CHECK(engine.start() && engine.start());   // (the second time it is running already)
    CHECK(eventually([&] { return told->answer(1) && told->answer(2) && told->answer(3); }));
    const auto good = told->answer(1), bad = told->answer(2);
    if (CHECK(good && bad))
        CHECK(good->error.empty() && !good->object.empty() && good->instance.empty() && !good->counter.empty() &&
              !bad->error.empty());
    CHECK(eventually([&] { return told->count() >= 3; }));
    CHECK(told->latest(1).value_or(-1) > 0 && !told->latest(2) && !told->latest(3));
    {
        std::lock_guard lk(told->mu);
        const CounterEngine::Sample &a = told->samples[1], &b = told->samples[2];
        CHECK(b.at > a.at && b.time >= a.time && b.interval == 0.25 && b.measured > 0);
    }

    // Paused, it says nothing. (One sample can be on its way when it is told.)
    engine.setInterval(0);
    Sleep(500);
    const size_t paused = told->count();
    Sleep(1000);
    CHECK(engine.interval() == 0 && told->count() == paused);
    // A counter whose instance is not there has no value, which is not a zero, and after a while a reason.
    engine.add(4, L"\\Processor Information(no-such-instance)\\% Processor Time");
    engine.setInterval(CounterEngine::kFastestMs);
    CHECK(eventually([&] { return told->answer(4).has_value(); }));
    if (told->answer(4)->error.empty()) {
        CHECK(eventually([&] { return told->latest(4).has_value(); }) && std::isnan(*told->latest(4)));
        CHECK(eventually([&] { return !told->silence(4).empty(); }));
    } else {
        skip(L"a counter without an instance", L"this Windows does not take it: " + told->answer(4)->error);
    }
    // Without counters there are no samples.
    engine.remove(1);
    engine.remove(4);
    Sleep(700);
    const size_t without = told->count();
    Sleep(700);
    CHECK(told->count() == without);
    engine.add(1, L"\\Memory\\Available MBytes");
    CHECK(eventually([&] { return told->count() > without; }));

    const double t0 = monotonicSeconds();
    engine.stop(60000);
    expect(monotonicSeconds() - t0 < 30, L"it ends when it is told to", format(L"%.2f s", monotonicSeconds() - t0));
    const size_t atEnd = told->count();
    Sleep(600);
    CHECK(told->count() == atEnd);
}

// Figures whose right answer is known from somewhere else.
void testKnownValues() {
    std::wstring error;
    double v = 0;
    {
        CounterSet set;
        const int limit = set.add(L"\\Memory\\Commit Limit", &error);
        const auto now = [] {
            PERFORMANCE_INFORMATION info{};
            info.cb = sizeof(info);
            return K32GetPerformanceInfo(&info, sizeof(info))
                       ? static_cast<double>(info.CommitLimit) * static_cast<double>(info.PageSize)
                       : 0.0;
        };
        // (It moves only when Windows changes the size of a page file.)
        double before = 0, after = 0;
        const bool agrees = eventually(
            [&] {
                before = now();
                const bool sampled = set.collect() && set.value(limit, v);
                after = now();
                return sampled && before == after && v == before;
            },
            3000);
        expect(limit >= 0 && before > 0 && agrees, L"\"Commit Limit\" is what the memory manager says",
               format(L"%.0f, wanted %.0f", v, before));
    }
    {
        // The processor time of all processes together, the idle one included, adds up to all
        // processors: hundreds of percent, which must not be cut off at 100.
        CounterSet set;
        const int total = set.add(L"\\Process(_Total)\\% Processor Time", &error);
        const DWORD processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        if (processors < 2)
            skip(L"values above 100 % are not cut off", L"one processor");
        else if (total < 0)
            skip(L"values above 100 % are not cut off", L"there is no total over all processes: " + error);
        else {
            set.collect();
            Sleep(500);
            const bool sampled = eventually([&] { return set.collect() && set.value(total, v); });
            expect(sampled && v > 100.5, L"values above 100 % are not cut off",
                   format(L"%.1f %% on %lu processors", v, processors));
        }
    }
}

void testLeaks() {
    int bad = 0;
    checkNoHandleLeft(L"making, sampling and destroying two sets of counters", 160, [&] {
        CounterSet a, b;
        double v = 0;
        const int x = a.add(L"\\Memory\\Available MBytes"), y = b.add(L"\\System\\Processes");
        bad += !(a.collect() && b.collect() && a.value(x, v) && b.value(y, v));
    });
    CHECK(bad == 0);   // two sets side by side both work, every time
}

// ---------------------------------------------------------------- typeperf
u64 localNow() {
    SYSTEMTIME st;
    FILETIME ft{};
    GetLocalTime(&st);
    SystemTimeToFileTime(&st, &ft);
    return fileTimeToU64(ft);
}

struct CsvRow {
    u64 time = 0;   // local time, 100 ns
    std::vector<double> values;
};

// "12/29/2026 18:46:03.225","23542.000000","67.868932"
bool parseCsvRow(const std::string& line, CsvRow& row) {
    int mo, d, y;
    int h, mi, s, ms;
    if (sscanf_s(line.c_str(), "\"%d/%d/%d %d:%d:%d.%d\"", &mo, &d, &y, &h, &mi, &s, &ms) != 7) return false;
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(y);
    st.wMonth = static_cast<WORD>(mo);
    st.wDay = static_cast<WORD>(d);
    st.wHour = static_cast<WORD>(h);
    st.wMinute = static_cast<WORD>(mi);
    st.wSecond = static_cast<WORD>(s);
    st.wMilliseconds = static_cast<WORD>(ms);
    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    row.time = fileTimeToU64(ft);
    row.values.clear();
    for (size_t pos = line.find("\",\""); pos != std::string::npos; pos = line.find("\",\"", pos)) {
        pos += 3;
        const std::string cell = line.substr(pos, line.find('"', pos) - pos);
        char* stop = nullptr;
        const double v = strtod(cell.c_str(), &stop);
        row.values.push_back(stop == cell.c_str() ? NAN : v);
    }
    return true;
}

// typeperf, writing one row a second into a pipe that a thread reads. Both end with the object.
class Typeperf {
public:
    Typeperf(const std::vector<std::wstring>& paths, int samples) {
        SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
        Handle write;
        if (!CreatePipe(read_.put(), write.put(), &inheritable, 0))
            abandon(L"no pipe: " + errorMessage(GetLastError()));
        SetHandleInformation(read_.get(), HANDLE_FLAG_INHERIT, 0);
        std::wstring arguments;
        for (const auto& p : paths)
            arguments += L"\"" + p + L"\" ";
        ChildOptions options;
        options.output = write.get();
        tool_.start(windowsDir() + L"\\System32\\typeperf.exe", arguments + format(L"-si 1 -sc %d", samples), options);
        write.reset();
        reader_ = std::thread([this] {
            std::string pending;
            char buf[4096];
            DWORD n = 0;
            while (ReadFile(read_.get(), buf, sizeof(buf), &n, nullptr) && n) {
                pending.append(buf, n);
                for (size_t eol; (eol = pending.find('\n')) != std::string::npos; pending.erase(0, eol + 1)) {
                    CsvRow row;
                    if (!parseCsvRow(pending.substr(0, eol), row)) continue;
                    std::lock_guard lk(mu_);
                    rows_.push_back(std::move(row));
                }
            }
        });
    }
    ~Typeperf() { finish(0); }
    // Lets it end by itself for a while, then ends it.
    void finish(DWORD waitMs) {
        tool_.waitForEnd(waitMs);
        tool_.end();   // closes the pipe, and with it ends the reader
        if (reader_.joinable()) reader_.join();
    }
    std::vector<CsvRow> rows() {
        std::lock_guard lk(mu_);
        return rows_;
    }

private:
    Handle read_;
    Child tool_;
    std::mutex mu_;
    std::vector<CsvRow> rows_;
    std::thread reader_;
};

// Writes to a file past the cache, so that the disk counters have something to show.
class DiskLoad {
public:
    explicit DiskLoad(const std::wstring& path) : worker_([this, path] { run(path); }) {}
    ~DiskLoad() {
        stop_ = true;
        worker_.join();
    }
    bool failed() const { return failed_; }

private:
    void run(const std::wstring& path) {
        constexpr DWORD kChunk = 64 * 1024, kFile = 4 * 1024 * 1024;
        const Handle f(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE,
                                   nullptr));
        void* block = VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        const ScopeExit release{[&] {
            if (block) VirtualFree(block, 0, MEM_RELEASE);
        }};
        failed_ = !f || !block;
        for (DWORD at = 0; !stop_ && !failed_; at = (at + kChunk) % kFile) {
            DWORD written = 0;
            LARGE_INTEGER position{};
            position.QuadPart = at;
            if (!SetFilePointerEx(f.get(), position, nullptr, FILE_BEGIN) ||
                !WriteFile(f.get(), block, kChunk, &written, nullptr))
                failed_ = true;
            Sleep(50);
        }
    }
    std::atomic<bool> stop_{false}, failed_{false};
    std::thread worker_;
};

void waitUntilLocal(u64 target) {
    for (;;) {
        const u64 now = localNow();
        if (now >= target) return;
        const u64 ms = (target - now) / 10000;
        if (ms > 20)
            Sleep(static_cast<DWORD>(ms - 18));
        else
            YieldProcessor();   // the last few milliseconds without a detour through the scheduler
    }
}

enum class Kind { Level, Count, Percent, Rate, Exact };
struct Item {
    std::wstring path;   // in the language of this Windows: typeperf takes no other
    Kind kind;
};

std::vector<Item> comparableCounters() {
    std::vector<Item> items;
    const auto objects = pdhEnumObjects();
    const auto add = [&](const wchar_t* object, const std::wstring& instance, const wchar_t* counter, Kind kind) {
        const auto o = localName(object), c = localName(counter);
        if (o && c && contains(objects, *o))
            items.push_back({pdhMakePath(*o, instance, *c), kind});
        else
            skip(std::wstring(object) + L": " + counter, L"this machine has no such counter");
    };
    add(L"Processor Information", L"_Total", L"% Processor Time", Kind::Percent);
    add(L"Memory", L"", L"Available MBytes", Kind::Level);
    add(L"System", L"", L"Processes", Kind::Count);
    add(L"PhysicalDisk", L"_Total", L"Disk Bytes/sec", Kind::Rate);
    add(L"PhysicalDisk", L"_Total", L"% Idle Time", Kind::Percent);
    // The network interface with the most traffic at the moment.
    std::vector<std::wstring> counters, instances;
    const auto network = localName(L"Network Interface"), bytes = localName(L"Bytes Total/sec");
    if (network && bytes && pdhEnumObjectItems(*network, counters, instances) && !instances.empty()) {
        CounterSet probe;
        std::vector<int> ids;
        for (const auto& instance : instances)
            ids.push_back(probe.add(pdhMakePath(*network, instance, *bytes)));
        probe.collect();
        Sleep(1000);
        probe.collect();
        double most = -1;
        std::wstring busiest = instances.front();
        for (size_t i = 0; i < ids.size(); ++i) {
            double v = 0;
            if (ids[i] >= 0 && probe.value(ids[i], v) && v > most) {
                most = v;
                busiest = instances[i];
            }
        }
        add(L"Network Interface", busiest, L"Bytes Total/sec", Kind::Rate);
        add(L"Network Interface", busiest, L"Current Bandwidth", Kind::Exact);
    } else {
        skip(L"Network Interface", L"this machine has none");
    }
    return items;
}

// Our samples and typeperf's, taken at the same moments. Two programs that sample the same second
// see nearly the same figures, not the same ones: this is why the case is left out by default.
void compareWithTypeperf() {
    const std::vector<Item> items = comparableCounters();
    if (items.empty()) return;
    CounterSet set;
    std::vector<int> ids;
    std::vector<std::wstring> paths;
    for (const auto& it : items) {
        std::wstring error;
        ids.push_back(set.add(it.path, &error));
        expect(ids.back() >= 0, it.path + L" is taken", error);
        paths.push_back(it.path);
    }
    constexpr int kTheirSamples = 9, kOurSamples = 5, kFirst = 3;   // the first of ours is the base for the rates
    Typeperf typeperf(paths, kTheirSamples);

    // typeperf samples at a fixed period and prints each row about a period late: the moment of
    // sample k is worked out from the rows seen so far, and ours is taken at that moment.
    if (!eventually([&] { return !typeperf.rows().empty(); }, 30000)) {
        skip(L"the comparison with typeperf", L"typeperf printed no samples");
        return;
    }
    std::vector<CsvRow> ours;
    for (int k = kFirst; k <= kFirst + kOurSamples; ++k) {
        const auto seen = typeperf.rows();
        const size_t last = seen.size() - 1;
        const double period =
            last > 0 ? static_cast<double>(static_cast<i64>(seen[last].time - seen[0].time)) / static_cast<double>(last)
                     : 1e7;
        const i64 target =
            static_cast<i64>(seen[last].time) + static_cast<i64>((k - static_cast<double>(last)) * period);
        if (target + 1'000'000 < static_cast<i64>(localNow())) {
            note(L"sample %d missed: this program was not running when it was due", k);
            continue;
        }
        waitUntilLocal(static_cast<u64>(target));
        const bool ok = set.collect();
        CsvRow row;
        row.time = localNow();
        for (const int id : ids) {
            double v = NAN;
            if (!ok || !set.value(id, v)) v = NAN;
            row.values.push_back(v);
        }
        ours.push_back(std::move(row));
    }
    typeperf.finish(30000);
    const auto theirs = typeperf.rows();
    note(L"rows from typeperf: %zu, samples of ours: %zu", theirs.size(), ours.size());

    struct Sum {
        double ours = 0, theirs = 0, worst = 0;
        int pairs = 0, noOurs = 0, noTheirs = 0;
    };
    std::vector<Sum> sums(items.size());
    int paired = 0;
    for (size_t s = 1; s < ours.size(); ++s) {
        const CsvRow* match = nullptr;
        i64 skew = 0;
        for (const auto& r : theirs) {
            const i64 d = std::abs(static_cast<i64>(r.time - ours[s].time));
            if (!match || d < skew) {
                match = &r;
                skew = d;
            }
        }
        if (!match || skew > 2'000'000 || match->values.size() < items.size()) {
            note(L"sample %zu: no row of typeperf within 200 ms", s);
            continue;
        }
        ++paired;
        for (size_t c = 0; c < items.size(); ++c) {
            const double a = ours[s].values[c], b = match->values[c];
            sums[c].noOurs += std::isnan(a);
            sums[c].noTheirs += std::isnan(b);
            if (std::isnan(a) || std::isnan(b)) continue;
            sums[c].ours += a;
            sums[c].theirs += b;
            sums[c].worst = std::max(sums[c].worst, std::fabs(a - b));
            ++sums[c].pairs;
        }
    }
    if (paired < kOurSamples - 1) {
        skip(L"the comparison with typeperf", format(L"only %d of %d samples fell together", paired, kOurSamples));
        return;
    }
    for (size_t c = 0; c < items.size(); ++c) {
        const Sum& s = sums[c];
        // A sample of ours without a value is our failure. One of typeperf's leaves nothing to compare with.
        if (!expect(s.noOurs == 0, items[c].path + L" has a value in every sample",
                    format(L"%d of %d without", s.noOurs, paired)))
            continue;
        if (s.noTheirs) {
            skip(items[c].path, format(L"typeperf had no value in %d of %d samples", s.noTheirs, paired));
            continue;
        }
        const double a = s.ours / s.pairs, b = s.theirs / s.pairs, off = std::fabs(a - b);
        bool close = false;
        switch (items[c].kind) {
            case Kind::Exact: close = s.worst == 0; break;
            // free memory moves a little between the two reads
            case Kind::Level: close = off <= std::fabs(b) * 0.01; break;
            case Kind::Count: close = s.worst <= 3; break;
            case Kind::Percent: close = off < 2.0 && s.worst < 6.0; break;   // percentage points
            case Kind::Rate: close = off < std::fabs(b) * 0.1 || off < 2048; break;
        }
        expect(close, items[c].path + L" agrees with typeperf",
               format(L"ours %.3f, typeperf %.3f on average; furthest apart %.3f", a, b, s.worst));
    }
}

void testTypeperf() {
    compareWithTypeperf();
}
void testTypeperfUnderLoad() {
    const TempFolder folder(L"load");
    const DiskLoad load(folder.file(L"load.bin"));
    compareWithTypeperf();
    CHECK(!load.failed());
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    // what the freshness case starts: something that runs until it is ended
    if (argc == 2 && !wcscmp(argv[1], L"child")) {
        Sleep(120000);
        return 0;
    }
    const wchar_t* moving = L"it compares two programs that sample a moving target, and takes 20 seconds";
    return runCases(argc, argv, L"counters_test",
                    {{L"objects", L"the list of counter objects", testObjects},
                     {L"items", L"the counters and instances of an object", testItems},
                     {L"freshness", L"a process that starts and ends", testFreshness},
                     {L"paths", L"building and splitting counter paths", testPaths},
                     {L"malformed", L"strings that are no counter path", testMalformedPaths},
                     {L"explain", L"the help text of a counter", testExplain},
                     {L"set", L"a set of counters: values, ids", testCounterSet},
                     {L"refused", L"counters that cannot be added", testRefusedCounters},
                     {L"series", L"the values of one counter over time", testSeries},
                     {L"engine", L"the thread that samples for the Counters page", testEngine},
                     {L"values", L"figures whose right answer is known", testKnownValues},
                     {L"leaks", L"making and destroying many sets", testLeaks},
                     {L"namespace", L"paths of every object and instance on this machine", testNamespace,
                      L"it loads every counter library that is installed", 600},
                     {L"typeperf", L"our samples next to typeperf's", testTypeperf, moving},
                     {L"typeperf-load", L"the same while this program writes to the disk", testTypeperfUnderLoad,
                      L"it writes about a megabyte a second to the disk for 20 seconds"}});
}
