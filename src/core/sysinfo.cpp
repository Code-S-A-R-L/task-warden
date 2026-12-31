// The fast path of the system sampler, in the spirit of the original Task Manager: the numbers that must
// never stall come straight from the kernel, on the caller's thread. Everything else is picked up from
// the slow lane (sysinfo_lane.h) as far as it has got.
#include "core/sysinfo.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <psapi.h>
// clang-format on

#include "core/nt.h"
#include "core/sysinfo_lane.h"
#include "core/sysinfo_net.h"

namespace tw {

const wchar_t* diskKindName(DiskKind kind) {
    switch (kind) {
        case DiskKind::HardDisk: return L"HDD";
        case DiskKind::SolidState: return L"SSD";
        case DiskKind::Removable: return L"Removable";
        case DiskKind::Unknown: break;
    }
    return L"Disk";
}

const wchar_t* netKindName(NetKind kind) {
    switch (kind) {
        case NetKind::Ethernet: return L"Ethernet";
        case NetKind::WiFi: return L"Wi-Fi";
        case NetKind::Cellular: return L"Cellular";
        case NetKind::VirtualEthernet: return L"Virtual Ethernet";
        case NetKind::Vpn: return L"VPN";
    }
    return L"";
}

namespace {

constexpr u32 kFirstLookMs = 120;         // how long the very first sample waits for drives and addresses
constexpr u32 kFirstNetMs = 60;           // ... and then for the first reading of the adapters
constexpr size_t kGroupProcessors = 64;   // a processor group never has more

// Fills `out` with one entry per active processor, group after group. The plain query answers for the
// processor group the calling thread happens to run in, and nothing in the answer says so: on a
// computer with more than 64 logical processors each group has to be asked for by number. Asked anew
// each time, so that processors added to a running system count from then on.
template <class Info>
bool queryProcessors(nt::SysInfoClass cls, std::vector<Info>& out) {
    const WORD groups = std::max<WORD>(1, GetActiveProcessorGroupCount());
    out.resize(groups * kGroupProcessors);
    constexpr ULONG kGroupBytes = (ULONG)(kGroupProcessors * sizeof(Info));
    size_t n = 0;
    for (WORD g = 0; g < groups; ++g) {
        USHORT group = g;
        ULONG got = 0;
        if (nt::ok(nt::NtQuerySystemInformationEx(cls, &group, sizeof(group), out.data() + n, kGroupBytes, &got))) {
            n += std::min<size_t>(got / sizeof(Info), kGroupProcessors);
            continue;
        }
        // Should a Windows not take the question by group, the plain one is all of a computer with one
        // group, and one group of any other: better than nothing, and CpuStats::logical says how much it is.
        if (!nt::ok(nt::NtQuerySystemInformation(cls, out.data(), kGroupBytes, &got))) return false;
        n = std::min<size_t>(got / sizeof(Info), kGroupProcessors);
        break;
    }
    out.resize(n);
    return n > 0;
}

float share(u64 part, u64 whole) {
    return (float)(100.0 * (double)part / (double)whole);
}

// What the drive did between two readings of its counters. Nothing is claimed when they do not
// follow from each other: counters start over when somebody switches them off and on.
void diskRates(const DISK_PERFORMANCE& before, const DISK_PERFORMANCE& now, DiskStats& out) {
    const auto delta = [](const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
        return b.QuadPart - a.QuadPart;
    };
    const LONGLONG elapsed = delta(before.QueryTime, now.QueryTime);
    const LONGLONG read = delta(before.BytesRead, now.BytesRead),
                   written = delta(before.BytesWritten, now.BytesWritten);
    const LONGLONG readTime = delta(before.ReadTime, now.ReadTime), writeTime = delta(before.WriteTime, now.WriteTime);
    if (elapsed <= 0 || read < 0 || written < 0 || readTime < 0 || writeTime < 0) return;
    if (now.ReadCount < before.ReadCount || now.WriteCount < before.WriteCount) return;
    const double idle = (double)delta(before.IdleTime, now.IdleTime);
    out.activePct = (float)std::clamp(100.0 * (1.0 - idle / (double)elapsed), 0.0, 100.0);
    const double seconds = (double)elapsed / 1e7;
    out.readBps = (double)read / seconds;
    out.writeBps = (double)written / seconds;
    const double transfers = (double)(now.ReadCount - before.ReadCount) + (double)(now.WriteCount - before.WriteCount);
    if (transfers > 0) out.responseMs = (double)(readTime + writeTime) / transfers / 1e4;
}

// ================================================================ the kernel queries
// Holds what the previous sample read, and buffers that are used over and over. Used by the sampling
// thread only.
class FastSampler {
public:
    void sampleCpu(CpuStats& out, double dt) {
        out.uptimeSec = GetTickCount64() / 1000;
        if (!queryProcessors(nt::SystemProcessorPerformanceInformation, cpu_)) return;
        const size_t n = cpu_.size();
        out.logical = (u32)n;
        out.coreUsage.assign(n, 0.f);
        out.coreKernel.assign(n, 0.f);
        if (prevCpu_.size() == n) {   // (another number of processors: the entries do not correspond, start over)
            u64 idle = 0, kernel = 0, user = 0;
            u64 dpc = 0, interrupt = 0, interrupts = 0;
            for (size_t i = 0; i < n; ++i) {
                const auto &a = prevCpu_[i], &b = cpu_[i];
                const LONGLONG dIdle = b.IdleTime.QuadPart - a.IdleTime.QuadPart;
                const LONGLONG dKernel = b.KernelTime.QuadPart - a.KernelTime.QuadPart;   // includes idle time
                const LONGLONG dUser = b.UserTime.QuadPart - a.UserTime.QuadPart;
                const LONGLONG total = dKernel + dUser;
                if (dIdle < 0 || dKernel < 0 || dUser < 0 || dIdle > total) continue;
                if (total > 0) {
                    out.coreUsage[i] = share((u64)(total - dIdle), (u64)total);
                    out.coreKernel[i] = dKernel >= dIdle ? share((u64)(dKernel - dIdle), (u64)total) : 0.f;
                }
                idle += (u64)dIdle;
                kernel += (u64)dKernel;
                user += (u64)dUser;
                dpc += (u64)std::max<LONGLONG>(0, b.DpcTime.QuadPart - a.DpcTime.QuadPart);
                interrupt += (u64)std::max<LONGLONG>(0, b.InterruptTime.QuadPart - a.InterruptTime.QuadPart);
                interrupts += (ULONG)(b.InterruptCount - a.InterruptCount);   // (a 32-bit counter that wraps)
            }
            if (const u64 total = kernel + user; total > 0) {
                out.usage = share(total - idle, total);
                out.kernel = kernel >= idle ? share(kernel - idle, total) : 0.f;
                out.dpcPct = share(dpc, total);
                out.interruptPct = share(interrupt, total);
            }
            if (dt > 0) out.interruptsPerSec = (double)interrupts / dt;
        }
        prevCpu_.swap(cpu_);

        if (!queryProcessors(nt::SystemInterruptInformation, interrupts_)) return;
        if (prevInterrupts_.size() == interrupts_.size() && dt > 0) {
            u64 switches = 0;
            for (size_t i = 0; i < interrupts_.size(); ++i)
                switches += (ULONG)(interrupts_[i].ContextSwitches - prevInterrupts_[i].ContextSwitches);
            out.contextSwitchesPerSec = (double)switches / dt;
        }
        prevInterrupts_.swap(interrupts_);
    }

    void sampleMemory(MemStats& out, u64 installed) {
        PERFORMANCE_INFORMATION pi{};
        pi.cb = sizeof(pi);
        if (!K32GetPerformanceInfo(&pi, sizeof(pi))) return;
        const u64 page = pi.PageSize;
        out.total = pi.PhysicalTotal * page;
        out.available = pi.PhysicalAvailable * page;
        out.used = out.total > out.available ? out.total - out.available : 0;
        out.commitUsed = pi.CommitTotal * page;
        out.commitLimit = pi.CommitLimit * page;
        out.pagedPool = pi.KernelPaged * page;
        out.nonPagedPool = pi.KernelNonpaged * page;
        out.usedPct = out.total ? share(out.used, out.total) : 0.f;

        // Page lists straight from the memory manager.
        if (askPageLists_) {
            nt::SystemMemoryListInfo ml{};
            ULONG got = 0;
            const nt::NTSTATUS st =
                nt::NtQuerySystemInformation(nt::SystemMemoryListInformation, &ml, sizeof(ml), &got);
            if (nt::ok(st)) {
                u64 standbyPages = 0;
                for (auto v : ml.PageCountByPriority)
                    standbyPages += v;
                out.standby = standbyPages * page;
                out.modified = (u64)(ml.ModifiedPageCount + ml.ModifiedNoWritePageCount) * page;
                out.freeZero = (u64)(ml.FreePageCount + ml.ZeroPageCount) * page;
                out.pageListsExact = true;
            } else if (neverAnswers(st)) {
                askPageLists_ = false;
            }
        }
        if (!out.pageListsExact) {
            out.standby = std::min<u64>(pi.SystemCache * page, out.available);
            out.freeZero = out.available - out.standby;
        }
        out.cached = out.standby + out.modified;
        if (installed > out.total) out.hardwareReserved = installed - out.total;
    }

    void sampleDisks(std::vector<DiskStats>& out, const std::vector<FoundDisk>& disks) {
        out.clear();   // (the caller may hand in the figures of the sample before)
        out.reserve(disks.size());
        diskNow_.clear();
        for (const FoundDisk& d : disks) {
            out.push_back(d.facts);
            DiskReading now{d.device->id, {}};
            DWORD got = 0;
            if (!DeviceIoControl(d.device->handle.get(), IOCTL_DISK_PERFORMANCE, nullptr, 0, &now.counters,
                                 sizeof(now.counters), &got, nullptr))
                continue;
            // Compared with the last reading of this very device - not of whatever had its number then -
            // or with the one that was taken when it was found.
            const auto before = std::find_if(diskBefore_.begin(), diskBefore_.end(),
                                             [&](const DiskReading& r) { return r.device == now.device; });
            if (before != diskBefore_.end())
                diskRates(before->counters, now.counters, out.back());
            else if (d.device->haveBaseline)
                diskRates(d.device->baseline, now.counters, out.back());
            diskNow_.push_back(now);
        }
        diskBefore_.swap(diskNow_);
    }

    static void sampleBattery(BatteryStats& out) {
        SYSTEM_POWER_STATUS sps{};
        if (!GetSystemPowerStatus(&sps)) return;
        out.present = sps.BatteryFlag != 255 && !(sps.BatteryFlag & 128);
        if (!out.present) return;
        out.onAc = sps.ACLineStatus == 1;
        out.percent = sps.BatteryLifePercent <= 100 ? sps.BatteryLifePercent : -1;   // 255: the battery does not say
        out.charging = (sps.BatteryFlag & 8) != 0;
        out.secondsRemaining = sps.BatteryLifeTime == (DWORD)-1 ? -1 : (int)sps.BatteryLifeTime;
        SYSTEM_BATTERY_STATE sbs{};
        if (nt::ok(nt::NtPowerInformation(SystemBatteryState, nullptr, 0, &sbs, sizeof(sbs)))) {
            out.rateMw = (int)(LONG)sbs.Rate;
            out.charging = sbs.Charging != 0;
            if (out.secondsRemaining < 0 && sbs.EstimatedTime != (DWORD)-1 && sbs.Discharging)
                out.secondsRemaining = (int)sbs.EstimatedTime;
        }
    }

private:
    struct DiskReading {
        u64 device = 0;   // DiskDevice::id
        DISK_PERFORMANCE counters{};
    };
    // Refused for good: missing rights, or a Windows that does not know the question. Any other failure
    // (no memory at the moment) is worth another try next time.
    static bool neverAnswers(nt::NTSTATUS st) {
        switch ((u32)st) {
            case 0xC0000022:   // STATUS_ACCESS_DENIED
            case 0xC0000061:   // STATUS_PRIVILEGE_NOT_HELD
            case 0xC0000002:   // STATUS_NOT_IMPLEMENTED
            case 0xC0000003:   // STATUS_INVALID_INFO_CLASS
            case 0xC0000004:   // STATUS_INFO_LENGTH_MISMATCH: the structure has changed
                return true;
            default: return false;
        }
    }

    std::vector<nt::SystemProcessorPerformanceInfo> cpu_, prevCpu_;
    std::vector<nt::SystemInterruptInfo> interrupts_, prevInterrupts_;
    bool askPageLists_ = true;
    std::vector<DiskReading> diskNow_, diskBefore_;
};

}   // namespace

// ================================================================ the sampler
struct SystemSampler::Impl {
    std::shared_ptr<const SystemInfo> info = readSystemInfo();
    SlowLane lane;
    NetCounters net;
    FastSampler fast;
    std::shared_ptr<const GpuFigures> gpu = std::make_shared<const GpuFigures>();   // of the last sample
    bool first = true;
};

SystemSampler::SystemSampler() : impl_(std::make_unique<Impl>()) {}
SystemSampler::~SystemSampler() = default;

void SystemSampler::sample(SystemStats& out, double dt) {
    Impl& m = *impl_;
    out.info = m.info;
    // The lane has been looking for drives and addresses since it was created; the very first sample gives
    // it a short, bounded moment to finish so they are already there. If a device is unresponsive we
    // simply carry on without them for now.
    const bool first = std::exchange(m.first, false);
    if (first) m.lane.waitForDiscovery(kFirstLookMs);
    const SlowResults slow = m.lane.results();
    // The adapters' counters are read on a thread of their own (core/sysinfo_net.h): asked for now, taken at
    // the end of this sample as far as they have come. They are usually there by then; when a driver keeps
    // the question, the figures of the reading before stand, and this thread does not wait.
    m.net.request(slow.addresses, slow.wifi);

    m.fast.sampleCpu(out.cpu, dt);
    out.cpu.currentMHz = slow.clockPct > 0 ? m.info->baseMHz * slow.clockPct / 100.0 : m.info->baseMHz;
    m.fast.sampleMemory(out.mem, m.info->installedMemory);
    m.fast.sampleDisks(out.disks, *slow.disks);
    FastSampler::sampleBattery(out.battery);
    out.battery.designCapacityMwh = slow.battery.designCapacityMwh;
    out.battery.fullChargeCapacityMwh = slow.battery.fullChargeCapacityMwh;
    out.battery.cycleCount = slow.battery.cycleCount;
    out.gpus = slow.gpu->adapters;
    m.gpu = slow.gpu;

    // Ask the lane for another cycle (coalesces if it is still busy). Always at the end: by then this
    // sample has made all its own calls, so nothing it does can queue behind a component the lane is
    // about to load.
    if (first) m.net.waitForFirst(kFirstNetMs);   // (so that the first picture has its adapters, if they come at once)
    out.nets = *m.net.latest();
    m.lane.noteHardware(m.net.sawWifiAdapter(), out.battery.present);
    m.lane.kick();
}

const std::unordered_map<u32, ProcGpu>& SystemSampler::processGpu() const {
    return impl_->gpu->perProcess;
}

void SystemSampler::setGpuAndClockEnabled(bool enabled) {
    impl_->lane.enableCounters(enabled);
}

bool SystemSampler::gpuAndClockEnabled() const {
    return impl_->lane.countersEnabled();
}

bool SystemSampler::collectSlowOnce(u32 timeoutMs) {
    return impl_->lane.collectOnce(timeoutMs);
}

}   // namespace tw
