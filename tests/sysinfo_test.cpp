// Tests for core/sysinfo and core/gpukmt: taking apart what firmware, devices and drivers say about
// themselves (made up here, and mostly wrong on purpose), and figures of this computer that have to
// hold on every one: no more memory in use than there is, one entry for each processor, no rate
// below zero.
#include "harness.h"

#include "core/gpukmt.h"
#include "core/sysinfo_parse.h"

#include <set>

using namespace tests;

namespace {

using Bytes = std::vector<u8>;

// ---------------------------------------------------------------- the memory table of the firmware
// A memory device as the firmware describes it, in the long form of the standard unless cut.
struct Module {
    u16 size = 0;                  // megabytes; with the top bit set, kilobytes; 0x7FFF: see `extended`
    u8 form = 0x09, type = 0x1A;   // DIMM, DDR4
    u16 speed = 3200, configured = 2933;
    u32 extended = 0;       // megabytes
    u8 technology = 0x03;   // ordinary memory
    size_t length = 0x5C;
};
void addStructure(Bytes& table, u8 type, size_t length, const Bytes& fields, const char* texts = "a\0b\0",
                  size_t textBytes = 4) {
    const size_t at = table.size();
    table.resize(at + length, 0);
    for (size_t i = 0; i < std::min(fields.size(), length); ++i)
        table[at + i] = fields[i];
    table[at] = type;
    table[at + 1] = static_cast<u8>(length);
    table.insert(table.end(), texts, texts + textBytes);
    table.push_back(0);   // (each text ends with a zero, and the set with another)
}
void add(Bytes& table, const Module& m) {
    Bytes f(0x5C, 0);
    const auto put = [&f](size_t at, const auto& v) {
        memcpy(&f[at], &v, sizeof(v));
    };
    put(0x0C, m.size);
    put(0x0E, m.form);
    put(0x12, m.type);
    put(0x15, m.speed);
    put(0x1C, m.extended);
    put(0x20, m.configured);
    put(0x28, m.technology);
    addStructure(table, 17, m.length, f);
}
// The block as Windows returns it: a header of eight bytes, the length of the table in its last four.
SystemInfo parse(const Bytes& table, std::optional<u32> claimed = {}, size_t cut = SIZE_MAX) {
    Bytes block(8, 0);
    const u32 length = claimed.value_or(static_cast<u32>(table.size()));
    memcpy(&block[4], &length, sizeof(length));
    block.insert(block.end(), table.begin(), table.end());
    block.resize(std::min(block.size(), cut));
    // a read past the end is a read past the end
    const std::unique_ptr<u8[]> exact(new u8[block.empty() ? 1 : block.size()]);
    if (!block.empty()) memcpy(exact.get(), block.data(), block.size());
    SystemInfo out;
    parseSmbiosMemory(exact.get(), block.size(), out);
    return out;
}
std::wstring textOf(const SystemInfo& s) {
    return format(L"%u of %u slots, %llu MB, %s %s, %u MHz", s.memorySlotsUsed, s.memorySlotsTotal,
                  s.installedMemory >> 20, s.memoryType.c_str(), s.memoryFormFactor.c_str(), s.memorySpeedMHz);
}

void testMemoryTable() {
    const auto check = [](const SystemInfo& s, const wchar_t* wanted, const wchar_t* what,
                          const std::source_location& at = std::source_location::current()) {
        expect(textOf(s) == wanted, what, textOf(s), at);
    };
    const auto one = [](const Module& m) {
        Bytes t;
        add(t, m);
        return parse(t);
    };
    const wchar_t* const nothing = L"0 of 0 slots, 0 MB,  , 0 MHz";
    {
        Bytes t;
        addStructure(t, 1, 0x1B, {});   // about something else
        add(t, {.size = 16384});
        add(t, {.size = 0});   // an empty slot
        add(t, {.size = 16384, .configured = 3000});
        addStructure(t, 127, 4, {}, "", 0);
        check(parse(t), L"2 of 3 slots, 32768 MB, DDR4 DIMM, 3000 MHz", L"two modules and an empty slot");
    }
    check(one({.size = 0xFFFF}), L"0 of 1 slots, 0 MB,  , 0 MHz", L"a size that is not known");
    check(one({.size = 0x8000 | 512}), L"1 of 1 slots, 0 MB, DDR4 DIMM, 2933 MHz", L"a size in kilobytes");
    check(one({.size = 0x7FFF, .extended = 65536}), L"1 of 1 slots, 65536 MB, DDR4 DIMM, 2933 MHz",
          L"a module of 64 GB has its size in another field");
    check(one({.size = 0x7FFF, .extended = 65536, .length = 0x1C}), L"1 of 1 slots, 32767 MB, DDR4 DIMM, 3200 MHz",
          L"... which an older table does not have");
    check(one({.size = 4096, .configured = 0}), L"1 of 1 slots, 4096 MB, DDR4 DIMM, 3200 MHz",
          L"the speed it is made for, when the real one is not known");
    check(one({.size = 4096, .form = 0xEE, .type = 0xEE}), L"1 of 1 slots, 4096 MB,  , 2933 MHz",
          L"kinds that nobody has heard of have no name");
    check(one({.size = 4096, .type = 0x22, .length = 0x15}), L"1 of 1 slots, 4096 MB, DDR5 DIMM, 0 MHz",
          L"the shortest form there is");
    // Flash and ROM chips are described the same way, and are no place for memory.
    for (const u8 type : {u8(0x09), u8(0x0A), u8(0x0D)})
        check(one({.size = 16, .type = type}), nothing, L"a flash chip is not counted");
    for (const u8 technology : {u8(0x05), u8(0x07)})
        check(one({.size = 16384, .technology = technology}), nothing, L"nor is a module that is a drive");

    // Lengths that lie.
    Bytes good;
    add(good, {.size = 8192});
    check(parse(good, 0xFFFFFFFF), L"1 of 1 slots, 8192 MB, DDR4 DIMM, 2933 MHz",
          L"a table that claims 4 GB is read as far as it goes");
    check(parse(good, 0), nothing, L"one that claims to be empty is");
    for (size_t cut = 0; cut <= 8; ++cut)
        check(parse(good, {}, cut), nothing, L"less than its header, or nothing behind it");
    int wrong = 0;
    for (size_t cut = 9; cut < 8 + good.size(); ++cut) {
        const SystemInfo s = parse(good, {}, cut);
        // the structure is there as a whole, or not at all
        wrong += s.memorySlotsTotal != (cut >= 8 + 0x5C ? 1u : 0u);
    }
    CHECK(wrong == 0);
    for (const u8 length : {u8(0), u8(3), u8(0xFF)}) {
        Bytes t = good;
        t[1] = length;
        check(parse(t), nothing, L"a structure shorter than its header, or longer than the table");
    }
    {
        Bytes t = good;
        t.resize(t.size() - 2);   // the last set of texts never ends
        add(t, {.size = 8192});   // (these texts end it, and what is between is not read)
        CHECK(parse(t).memorySlotsTotal <= 2 && parse(t).memorySlotsTotal >= 1);
    }
    Random random(17);
    size_t most = 0;
    for (int round = 0; round < 20000; ++round) {
        Bytes noise(random.below(400));
        for (u8& v : noise)
            v = random.byte();
        if (!noise.empty() && round % 2) noise[0] = 17;
        const SystemInfo s = parse(noise, round % 3 ? std::optional<u32>() : std::optional<u32>(random.next()));
        most = std::max<size_t>(most, s.memorySlotsTotal);
        if (s.memorySlotsUsed > s.memorySlotsTotal || s.memorySlotsTotal * size_t(0x15) > noise.size())
            return void(expect(false, L"noise gives no more slots than it has room for", textOf(s)));
    }
    note(L"20000 tables of noise: at most %zu slots in one", most);
}

// ---------------------------------------------------------------- texts and names of devices
void testDescriptors() {
    static constexpr u8 block[] = {'a', 'b', 'c', 0, 'd', 'e', 'f'};
    const auto at = [](size_t offset, size_t size = sizeof(block)) {
        const std::unique_ptr<u8[]> exact(new u8[size]);
        memcpy(exact.get(), block, size);
        return descriptorText(exact.get(), size, offset);
    };
    CHECK(at(1) == L"bc" && at(4) == L"def");   // the second has no end but that of the block
    CHECK(at(0).empty() && at(3).empty());      // 0 stands for "not given"
    CHECK(at(7).empty() && at(8).empty() && at(0xFFFFFFFF).empty() && at(SIZE_MAX).empty());
    CHECK(at(6) == L"f" && at(4, 5) == L"d");
    CHECK(descriptorText(nullptr, 0, 0).empty());
    CHECK(deviceText(L"  Samsung SSD \r\n") == L"Samsung SSD" && deviceText(L"a\x1B[31mb\tc") == L"a [31mb c" &&
          deviceText(L"\x0001\x009F").empty() && deviceText(L"").empty());
}

void testGpuInstances() {
    const std::wstring whole = L"pid_1234_luid_0x00000000_0x0000D3A5_phys_0_eng_3_engtype_3D";
    GpuInstance g;
    CHECK(parseGpuInstance(whole, g) && g.pid == 1234 && g.engine == 3);
    // memory: no engine
    CHECK(parseGpuInstance(L"pid_1234_luid_0x00000000_0x0000D3A5_phys_0", g) && g.pid == 1234 && g.engine == -1);
    CHECK(parseGpuInstance(L"pid_4294967295_luid_0x0_0x1_phys_0", g) && g.pid == 0xFFFFFFFF);
    for (const wchar_t* bad :
         {L"", L"pid_", L"pid_1234", L"pid_x_luid_0x0_0x1", L"luid_0x0_0x1_phys_0_eng_3",
          L"pid_4294967296_luid_0x0_0x1", L"pid_12345678901_luid_0x0_0x1", L"pid_-1_luid_0x0_0x1"}) {
        g.pid = 77;
        const bool taken = parseGpuInstance(bad, g);
        expect(!taken, std::wstring(L"not the name of a counter: ") + bad);
    }
    CHECK(parseGpuInstance(L"pid_5_luid_0x0_0x1_phys_0_eng_99999999999_engtype_3D", g) && g.engine == -1);
    CHECK(parseGpuInstance(L"pid_5_luid_0x0_0x1_phys_0_eng_70000_engtype_3D", g) && g.engine == -1);
    // Cut off anywhere, also inside a number: what lies behind the end is not looked at.
    int wrong = 0;
    for (size_t n = 0; n <= whole.size(); ++n) {
        const std::unique_ptr<wchar_t[]> exact(new wchar_t[n ? n : 1]);
        memcpy(exact.get(), whole.data(), n * sizeof(wchar_t));
        const bool taken = parseGpuInstance(std::wstring_view(exact.get(), n), g);
        wrong += taken && (g.pid != 1234 || (g.engine != -1 && g.engine != 3));
        wrong += taken != (n >= whole.find(L"luid_0x") + 7);
    }
    CHECK(wrong == 0);
}

// ---------------------------------------------------------------- this computer
bool plausible(double v, double most = 1e15) {
    return v >= 0 && v <= most;
}   // (false for a figure that is no number)

void testFigures() {
    SystemSampler sampler;
    SystemStats s;
    sampler.sample(s, 0);
    Sleep(500);
    sampler.sample(s, 0.5);

    const DWORD processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    expect(s.cpu.coreUsage.size() == processors && s.cpu.coreKernel.size() == processors && s.cpu.logical == processors,
           L"one entry for each logical processor", format(L"%zu, wanted %lu", s.cpu.coreUsage.size(), processors));
    bool sane = plausible(s.cpu.usage, 100) && plausible(s.cpu.kernel, 100) && s.cpu.kernel <= s.cpu.usage + 0.5f;
    for (const float v : s.cpu.coreUsage)
        sane = sane && plausible(v, 100);
    for (const float v : s.cpu.coreKernel)
        sane = sane && plausible(v, 100);
    expect(sane, L"every load is between nothing and everything",
           format(L"%g %%, of it %g %% in the kernel", s.cpu.usage, s.cpu.kernel));
    const u64 upFor = GetTickCount64() / 1000;
    expect(s.cpu.uptimeSec <= upFor + 5 && s.cpu.uptimeSec + 5 >= upFor, L"how long Windows has been up",
           format(L"%llu s, wanted %llu", s.cpu.uptimeSec, upFor));
    CHECK(plausible(s.cpu.contextSwitchesPerSec) && plausible(s.cpu.interruptsPerSec) && plausible(s.cpu.dpcPct, 100) &&
          plausible(s.cpu.interruptPct, 100));

    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    GlobalMemoryStatusEx(&m);
    expect(s.mem.total == m.ullTotalPhys, L"the memory Windows can use",
           format(L"%llu, wanted %llu", s.mem.total, m.ullTotalPhys));
    CHECK(s.mem.used <= s.mem.total && s.mem.available <= s.mem.total && s.mem.used + s.mem.available == s.mem.total);
    CHECK(s.mem.commitUsed <= s.mem.commitLimit && s.mem.commitLimit >= s.mem.total / 4 &&
          plausible(s.mem.usedPct, 100));

    size_t volumes = 0;
    for (const DiskStats& d : s.disks) {
        bool ok =
            plausible(d.activePct, 100) && plausible(d.readBps) && plausible(d.writeBps) && plausible(d.responseMs);
        for (const VolumeInfo& v : d.volumes) {
            ++volumes;
            ok = ok && v.free <= v.total;
        }
        expect(ok, L"a drive with figures that can be",
               format(L"drive %u: %g %%, %g B/s, %g B/s, %g ms", d.index, d.activePct, d.readBps, d.writeBps,
                      d.responseMs));
    }
    std::set<u64> adapters;
    for (const NetStats& n : s.nets) {
        adapters.insert(n.luid);
        expect(plausible(n.sendBps) && plausible(n.recvBps) && n.signalPct >= -1 && n.signalPct <= 100,
               L"an adapter with figures that can be", n.name + format(L": %g B/s, %g B/s", n.sendBps, n.recvBps));
    }
    std::wstring listed;
    for (const NetStats& n : s.nets)
        listed += format(L" [%llX ", n.luid) + n.name + L"]";
    expect(adapters.size() == s.nets.size(), L"each adapter is listed once", listed);
    CHECK(!s.battery.present || (s.battery.percent >= -1 && s.battery.percent <= 100));
    note(L"%zu drives with %zu volumes, %zu network adapters", s.disks.size(), volumes, s.nets.size());
}

void testGraphics() {
    GpuKernel gpu;
    const std::vector<KernelGpu> adapters = gpu.adapters();
    KernelGpuLoad load;
    CHECK(!gpu.sample(adapters.size(), load) && !gpu.sample(SIZE_MAX, load));   // there is no such adapter
    note(L"%zu graphics adapters; %s", adapters.size(),
         exclusiveFullscreenOwned() ? L"a program owns a display" : L"no program owns a display");
    if (adapters.empty()) return skip(L"the graphics adapters", L"the graphics kernel of this computer names none");
    std::set<u64> seen;
    for (const KernelGpu& a : adapters)
        seen.insert(a.luid);
    CHECK(seen.size() == adapters.size());   // each once
    for (size_t i = 0; i < adapters.size(); ++i) {
        if (!gpu.sample(i, load)) {
            skip(adapters[i].name, L"it does not answer");
            continue;
        }
        Sleep(200);
        const bool again = gpu.sample(i, load);
        const auto pct = [](float v) {
            return plausible(v, 100.5);
        };
        const bool ok = pct(load.usage) && pct(load.engine3D) && pct(load.engineCopy) && pct(load.engineVideoDecode) &&
                        pct(load.engineVideoEncode) && pct(load.engineCompute) && pct(load.engineVideoProcessing);
        expect(again && ok && load.temperatureC < 200 && load.temperatureC >= -1,
               adapters[i].name + L" gives figures that can be",
               format(L"%g %%, %g degrees", load.usage, load.temperatureC));
    }
    CHECK(gpu.adapters().size() == adapters.size());
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"sysinfo_test",
                    {{L"memory-table", L"the firmware's table of memory modules, whole and damaged", testMemoryTable},
                     {L"descriptors", L"texts out of the descriptions of devices", testDescriptors},
                     {L"gpu-names", L"names of the graphics counters", testGpuInstances},
                     {L"figures", L"processors, memory, drives and network of this computer", testFigures},
                     {L"graphics", L"graphics adapters of this computer", testGraphics}});
}
