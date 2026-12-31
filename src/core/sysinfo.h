// System-wide performance sampling: CPU, memory, disks, network adapters, GPUs, battery.
//
// The parts: sysinfo.cpp takes the sample (kernel queries only), sysinfo_lane.* gathers on a thread of its
// own what a Windows component has to be asked for, sysinfo_static.cpp reads the facts that do not change,
// and sysinfo_parse.* takes apart what firmware, devices and drivers hand us.
#pragma once

#include "core/common.h"

namespace tw {

// ---------------------------------------------------------------- static hardware facts
struct SystemInfo {
    std::wstring machineName;
    std::wstring osName;      // "Windows 11 Enterprise"
    std::wstring osVersion;   // "10.0.26300.1234 (24H2)"
    u64 bootTime = 0;         // FILETIME, as the kernel recorded it

    std::wstring cpuName;
    u32 sockets = 1, cores = 0, logical = 0;
    u32 performanceCores = 0, efficiencyCores = 0;   // 0/0 on non-hybrid CPUs
    double baseMHz = 0;
    u64 l1Cache = 0, l2Cache = 0, l3Cache = 0;   // bytes, summed over all cores
    bool virtualizationEnabled = false;          // programs here can use hardware virtualization
    // Windows runs on a hypervisor: its own (Hyper-V, core isolation) or somebody else's
    bool hypervisorPresent = false;
    bool virtualMachine = false;   // ... somebody else's: this computer is a guest

    u64 installedMemory = 0;   // bytes, from SMBIOS (0 if unknown)
    u32 memorySlotsUsed = 0, memorySlotsTotal = 0;
    u32 memorySpeedMHz = 0;
    std::wstring memoryFormFactor;   // "SODIMM", "DIMM", ...
    std::wstring memoryType;         // "DDR4", "DDR5", ...
};

// ---------------------------------------------------------------- per-tick statistics
struct CpuStats {
    float usage = 0;                // 0..100, all processors of all processor groups
    float kernel = 0;               // time in the kernel, 0..100 of the capacity (part of `usage`, not a share of it)
    std::vector<float> coreUsage;   // one per active logical processor, group after group
    std::vector<float> coreKernel;
    u32 logical = 0;   // processors this sample covers: what 100 % of anything is divided by
    double currentMHz = 0;
    u64 uptimeSec = 0;   // (how many processes and threads there are: Snapshot::totals in core/process.h)
    double contextSwitchesPerSec = 0;
    double interruptsPerSec = 0;
    float dpcPct = 0, interruptPct = 0;
};

struct MemStats {
    u64 total = 0;   // visible physical memory
    u64 available = 0;
    u64 used = 0;   // total - available
    u64 commitUsed = 0, commitLimit = 0;
    u64 cached = 0;   // standby + modified
    u64 standby = 0, modified = 0, freeZero = 0;
    // False: Windows did not give out its page lists. `standby` is then the size of the file cache
    // instead, and `modified` is not known (0; such pages count as used): an estimate, to be shown as one.
    bool pageListsExact = false;
    u64 pagedPool = 0, nonPagedPool = 0;
    u64 hardwareReserved = 0;
    float usedPct = 0;
};

struct VolumeInfo {
    std::wstring letter;   // "C:"
    std::wstring label;
    std::wstring fileSystem;
    u64 total = 0, free = 0;
};

enum class DiskKind : u8 { Unknown, HardDisk, SolidState, Removable };
const wchar_t* diskKindName(DiskKind kind);   // "Disk", "HDD", "SSD", "Removable"

struct DiskStats {
    u32 index = 0;   // PhysicalDriveN
    std::wstring model;
    DiskKind type = DiskKind::Unknown;
    std::wstring kind;      // diskKindName(type), to show; decisions are made on `type`
    std::wstring bus;       // "NVMe", "SATA", "USB", ... to show
    std::wstring letters;   // "C: D:"
    u64 size = 0;
    bool systemDisk = false;
    float activePct = 0;   // 0..100
    double readBps = 0, writeBps = 0;
    double responseMs = 0;   // average per transfer during the interval
    std::vector<VolumeInfo> volumes;
};

enum class NetKind : u8 { Ethernet, WiFi, Cellular, VirtualEthernet, Vpn };   // in the order they are listed
const wchar_t* netKindName(NetKind kind);   // "Ethernet", "Wi-Fi", "Cellular", "Virtual Ethernet", "VPN"

struct NetStats {
    u64 luid = 0;
    std::wstring name;          // connection name ("Wi-Fi", "Ethernet")
    std::wstring description;   // adapter description
    NetKind type = NetKind::Ethernet;
    std::wstring kind;   // netKindName(type), to show; decisions are made on `type`
    std::wstring ipv4, ipv6;
    std::wstring ssid;    // Wi-Fi only
    int signalPct = -1;   // Wi-Fi only
    u64 linkSpeedBps = 0;
    double sendBps = 0, recvBps = 0;   // bytes per second
    u64 totalSent = 0, totalRecv = 0;
};

struct GpuStats {
    u64 luid = 0;
    std::wstring name;
    float usage = 0;   // busiest engine, 0..100
    float engine3D = 0, engineCopy = 0, engineVideoDecode = 0, engineVideoEncode = 0, engineCompute = 0;
    float engineVideoProcessing = 0;   // scaling and colour conversion of video
    u64 dedicatedUsed = 0, dedicatedTotal = 0;
    u64 sharedUsed = 0, sharedTotal = 0;
    float temperatureC = -1;   // < 0 when unavailable
    float powerPct = -1;
    u32 fanRpm = 0;
};

struct BatteryStats {
    bool present = false;
    bool onAc = false;
    bool charging = false;
    int percent = -1;   // 0..100; -1 when the battery does not say
    int rateMw = 0;     // + charging, - discharging
    int secondsRemaining = -1;
    u32 designCapacityMwh = 0, fullChargeCapacityMwh = 0, cycleCount = 0;
};

struct SystemStats {
    CpuStats cpu;
    MemStats mem;
    std::vector<DiskStats> disks;
    std::vector<NetStats> nets;
    std::vector<GpuStats> gpus;
    BatteryStats battery;
    std::shared_ptr<const SystemInfo> info;
};

// Per-process GPU usage, produced as a by-product of GPU sampling.
struct ProcGpu {
    float usage = 0;   // busiest engine for this process
    u64 dedicated = 0, shared = 0;
};

class SystemSampler {
public:
    SystemSampler();
    // Waits two seconds at most for the slow lane: one that is stuck in a Windows component is let go of.
    ~SystemSampler();
    SystemSampler(const SystemSampler&) = delete;
    SystemSampler& operator=(const SystemSampler&) = delete;

    // Takes one sample. `dt` is the wall-clock time since the previous call in seconds
    // (0 on the first call). Not thread-safe: call from one thread.
    //
    // This is the fast path: it only issues direct kernel queries (CPU, memory lists, disk and
    // network counters, power state) and never waits on a Windows service or component - but for a
    // tenth of a second in the very first call, so that drives and addresses are there from the start.
    // Figures that do need a component - per-process GPU figures, live clock speed, adapter addresses,
    // Wi-Fi, drive and volume discovery, battery health - are gathered by an internal slow-lane thread
    // and the latest results are merged in here, so a stuck component cannot stall the caller.
    void sample(SystemStats& out, double dt);

    // Per-process GPU data from the most recent sample(). Valid until the next one.
    const std::unordered_map<u32, ProcGpu>& processGpu() const;

    // Whether GPU figures and the processor's live clock speed are collected: everything that needs the
    // performance-counter library, and the graphics kernel with it.
    void setGpuAndClockEnabled(bool enabled);
    bool gpuAndClockEnabled() const;
    // The same under a shorter name.
    void setGpuEnabled(bool enabled) { setGpuAndClockEnabled(enabled); }
    bool gpuEnabled() const { return gpuAndClockEnabled(); }

    // For one-shot callers (the CLI): everything the slow lane gathers, gathered once more now and in full,
    // whatever its age, for the next sample(). Waits `timeoutMs` at most; false when that was not
    // enough or there is no lane (sample() then has what did arrive).
    bool collectSlowOnce(u32 timeoutMs);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The static facts, read afresh: registry, firmware table and a few kernel queries.
std::shared_ptr<const SystemInfo> readSystemInfo();

}   // namespace tw
