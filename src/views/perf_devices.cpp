#include "views/perf_devices.h"

namespace app {

using namespace tw;
using namespace ui;

DeviceSource::DeviceSource(const Snapshot& snap, PerfSeries& s)
    : stats(snap.sys), totals(snap.totals), info([&]() -> const SystemInfo& {
          static const SystemInfo nothingKnown;
          return snap.sys.info ? *snap.sys.info : nothingKnown;
      }()),
      series(s) {}

namespace {

std::wstring percent(double v) {
    return fmtPercent(v, 0);
}

// "used / all of it"
std::wstring share(u64 used, u64 total) {
    return fmtBytes(used) + L" / " + fmtBytes(total);
}

DeviceGraph graph(std::wstring title, GraphPlace place, std::vector<DeviceGraph::Line> lines) {
    DeviceGraph g;
    g.title = std::move(title);
    g.place = place;
    g.lines = std::move(lines);
    return g;
}

const DiskStats* findDisk(const SystemStats& s, const Device& d) {
    for (const DiskStats& disk : s.disks)
        if (disk.index == d.disk) return &disk;
    return nullptr;
}

const NetStats* findNet(const SystemStats& s, const Device& d) {
    for (const NetStats& net : s.nets)
        if (net.luid == d.adapter) return &net;
    return nullptr;
}

const GpuStats* findGpu(const SystemStats& s, const Device& d) {
    for (const GpuStats& gpu : s.gpus)
        if (gpu.luid == d.adapter) return &gpu;
    return nullptr;
}

std::wstring diskTitle(const DiskStats& d) {
    return format(L"Disk %u", d.index) + (d.letters.empty() ? std::wstring() : L" (" + d.letters + L")");
}

class Processor : public DeviceKind {
public:
    void list(const SystemStats&, std::vector<Device>& out) const override { out.push_back(Device{DeviceType::Cpu}); }

    DeviceTile tile(const DeviceSource& from, const Device&) const override {
        const CpuStats& cpu = from.stats.cpu;
        return {L"CPU",    percent(cpu.usage) + L"  " + fmtFrequency(cpu.currentMHz),
                icon::Cpu, &from.series.cpu,
                100,       Series::Blue};
    }

    DeviceHeading heading(const DeviceSource& from, const Device&) const override {
        return {L"CPU", from.info.cpuName};
    }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device&,
                                    const GraphOptions& options) const override {
        std::vector<DeviceGraph> out;
        const PerfSeries& h = from.series;
        if (options.perCore && !h.cores.empty()) {
            out.reserve(h.cores.size());
            for (size_t i = 0; i < h.cores.size(); ++i) {
                out.push_back(graph(format(L"CPU %zu", i), GraphPlace::Cells, {{&h.cores[i], Series::Blue}}));
                out.back().labels = false;
            }
            return out;
        }
        out.push_back(graph(L"% Utilization", GraphPlace::Main, {{&h.cpu, Series::Blue, L"Total"}}));
        if (options.kernelTime) out.back().lines.push_back({&h.cpuKernel, Series::Orange, L"Kernel", false});
        return out;
    }

    DeviceDetails details(const DeviceSource& from, const Device&) const override {
        const CpuStats& cpu = from.stats.cpu;
        const SystemInfo& info = from.info;
        DeviceDetails d;
        d.figure(L"Utilization", percent(cpu.usage));
        d.figure(L"Speed", fmtFrequency(cpu.currentMHz));
        d.figure(L"Kernel", percent(cpu.kernel));
        d.row();
        d.figure(L"Processes", fmtCount(from.totals.processes));
        d.figure(L"Threads", fmtCount(from.totals.threads));
        d.figure(L"Handles", fmtCount(from.totals.handles));
        d.row();
        d.figure(L"Up time", fmtDuration(cpu.uptimeSec), DeviceDetails::kWidestFigure);
        d.figure(L"Context switches/s", fmtCompact(cpu.contextSwitchesPerSec));
        d.figure(L"Interrupts/s", fmtCompact(cpu.interruptsPerSec));
        d.fact(L"Base speed", fmtFrequency(info.baseMHz));
        d.fact(L"Sockets", format(L"%u", info.sockets));
        d.fact(L"Cores", info.performanceCores ? format(L"%u (%u performance + %u efficiency)", info.cores,
                                                        info.performanceCores, info.efficiencyCores)
                                               : format(L"%u", info.cores));
        d.fact(L"Logical processors", format(L"%u", info.logical));
        d.fact(L"Virtualization",
               info.virtualMachine
                   ? (info.virtualizationEnabled ? L"This is a virtual machine; nested virtualization enabled"
                                                 : L"This is a virtual machine")
               : info.virtualizationEnabled ? L"Enabled"
                                            : L"Disabled");
        d.fact(L"L1 cache", fmtBytes(info.l1Cache));
        d.fact(L"L2 cache", fmtBytes(info.l2Cache));
        d.fact(L"L3 cache", fmtBytes(info.l3Cache));
        return d;
    }

    float usualDetailsHeight() const override { return 168; }
};

class PhysicalMemory : public DeviceKind {
public:
    void list(const SystemStats&, std::vector<Device>& out) const override {
        out.push_back(Device{DeviceType::Memory});
    }

    DeviceTile tile(const DeviceSource& from, const Device&) const override {
        const MemStats& m = from.stats.mem;
        constexpr double kGB = 1024.0 * 1024.0 * 1024.0;
        const std::wstring inUse = fmtNumber((double)m.used / kGB, 1) + L" / " + fmtNumber((double)m.total / kGB, 1) +
                                   L" GB (" + percent(m.usedPct) + L")";
        return {L"Memory", inUse, icon::Memory, &from.series.memPct, 100, Series::Violet};
    }

    DeviceHeading heading(const DeviceSource& from, const Device&) const override {
        const SystemInfo& info = from.info;
        return {L"Memory", fmtBytes(info.installedMemory ? info.installedMemory : from.stats.mem.total) +
                               (info.memoryType.empty() ? std::wstring() : L" " + info.memoryType)};
    }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device&, const GraphOptions&) const override {
        const MemStats& m = from.stats.mem;
        std::vector<DeviceGraph> out;
        out.push_back(graph(L"Memory in use", GraphPlace::Main, {{&from.series.memPct, Series::Violet, L"In use"}}));
        out.back().topLabel = fmtBytes(m.total);
        out.push_back(
            graph(L"Committed", GraphPlace::Below, {{&from.series.commitPct, Series::Aqua, L"Commit charge"}}));
        out.back().topLabel = fmtBytes(m.commitLimit);
        return out;
    }

    std::array<u64, 2> graphScales(const DeviceSource& from, const Device&) const override {
        return {from.stats.mem.total, from.stats.mem.commitLimit};
    }

    DeviceDetails details(const DeviceSource& from, const Device&) const override {
        const MemStats& m = from.stats.mem;
        const SystemInfo& info = from.info;
        DeviceDetails d;
        if (m.pageListsExact) {
            d.partsTitle = L"Memory composition";
            d.parts = {{L"In use", m.used > m.modified ? m.used - m.modified : m.used, Series::Violet},
                       {L"Modified", m.modified, Series::Orange},
                       {L"Standby", m.standby, Series::Aqua},
                       {L"Free", m.freeZero, Series::Blue, true}};
        } else {
            d.partsTitle = L"Memory composition, estimated: Windows did not give out its lists of memory pages";
            d.parts = {{L"In use, with modified pages (their share is unknown)", m.used, Series::Violet},
                       {L"Standby (estimate)", m.standby, Series::Aqua},
                       {L"Free (estimate)", m.freeZero, Series::Blue, true}};
        }
        d.figure(L"In use (compressed)",
                 format(L"%s (%s)", fmtBytes(m.used).c_str(), fmtBytes(from.totals.compressed).c_str()),
                 DeviceDetails::kWidestFigure);
        d.figure(L"Available", fmtBytes(m.available));
        d.row();
        d.figure(L"Committed", share(m.commitUsed, m.commitLimit), DeviceDetails::kWidestFigure);
        d.figure(m.pageListsExact ? L"Cached" : L"Cached (estimate)", fmtBytes(m.cached));
        d.row();
        d.figure(L"Paged pool", fmtBytes(m.pagedPool));
        d.figure(L"Non-paged pool", fmtBytes(m.nonPagedPool));
        d.fact(L"Installed", info.installedMemory ? fmtBytes(info.installedMemory) : L"");
        d.fact(L"Type", info.memoryType);
        d.fact(L"Speed", info.memorySpeedMHz ? format(L"%u MHz", info.memorySpeedMHz) : L"");
        d.fact(L"Slots used",
               info.memorySlotsTotal ? format(L"%u of %u", info.memorySlotsUsed, info.memorySlotsTotal) : L"");
        d.fact(L"Form factor", info.memoryFormFactor);
        d.fact(L"Hardware reserved", m.hardwareReserved ? fmtBytes(m.hardwareReserved) : L"");
        return d;
    }

    float usualDetailsHeight() const override { return 232; }
};

class PhysicalDisk : public DeviceKind {
public:
    void list(const SystemStats& stats, std::vector<Device>& out) const override {
        int n = 0;
        for (const DiskStats& disk : stats.disks)
            out.push_back(Device{.type = DeviceType::Disk, .ordinal = n++, .disk = disk.index});
    }

    DeviceTile tile(const DeviceSource& from, const Device& device) const override {
        DeviceTile t;
        t.glyph = icon::Disk;
        t.series = Series::Aqua;
        if (const DiskStats* d = findDisk(from.stats, device)) {
            t.title = diskTitle(*d);
            t.detail = d->kind + L"  " + percent(d->activePct);
        }
        if (const PerfSeries::Disk* h = from.series.disk(device.disk)) t.history = &h->active;
        return t;
    }

    DeviceHeading heading(const DeviceSource& from, const Device& device) const override {
        const DiskStats* d = findDisk(from.stats, device);
        return d ? DeviceHeading{diskTitle(*d), d->model} : DeviceHeading{};
    }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device& device,
                                    const GraphOptions&) const override {
        std::vector<DeviceGraph> out;
        const PerfSeries::Disk* h = from.series.disk(device.disk);
        if (!h) return out;
        out.push_back(graph(L"Active time", GraphPlace::Main, {{&h->active, Series::Aqua, L"Active"}}));
        DeviceGraph rate = graph(L"Transfer rate", GraphPlace::Below,
                                 {{&h->read, Series::Blue, L"Read"}, {&h->write, Series::Orange, L"Write", false}});
        rate.fullScale = 0;
        rate.leastScale = 100 * 1024;   // 100 KB/s: an idle disk's odd write is not a mountain
        rate.unitBase = 1024;
        rate.format = [](float v) {
            return fmtRate(v);
        };
        out.push_back(std::move(rate));
        return out;
    }

    DeviceDetails details(const DeviceSource& from, const Device& device) const override {
        DeviceDetails d;
        const DiskStats* disk = findDisk(from.stats, device);
        if (!disk) return d;
        d.figure(L"Active time", percent(disk->activePct));
        d.figure(L"Average response time", fmtNumber(disk->responseMs, 1) + L" ms", DeviceDetails::kWidestFigure);
        d.row();
        d.figure(L"Read speed", fmtRate(disk->readBps), DeviceDetails::kWideFigure);
        d.figure(L"Write speed", fmtRate(disk->writeBps), DeviceDetails::kWideFigure);
        for (const VolumeInfo& v : disk->volumes)
            d.volumes.push_back({v.letter + (v.label.empty() ? std::wstring() : L"  " + v.label) +
                                     (v.fileSystem.empty() ? std::wstring() : L"  (" + v.fileSystem + L")"),
                                 v.total, v.free});
        d.fact(L"Capacity", fmtBytes(disk->size));
        d.fact(L"Type", disk->kind + (disk->bus.empty() ? std::wstring() : L" (" + disk->bus + L")"));
        d.fact(L"System disk", disk->systemDisk ? L"Yes" : L"No");
        return d;
    }

    float usualDetailsHeight() const override { return 196; }
};

class NetworkAdapter : public DeviceKind {
public:
    void list(const SystemStats& stats, std::vector<Device>& out) const override {
        int n = 0;
        for (const NetStats& net : stats.nets)
            out.push_back(Device{.type = DeviceType::Network, .ordinal = n++, .adapter = net.luid});
    }

    DeviceTile tile(const DeviceSource& from, const Device& device) const override {
        DeviceTile t;
        t.glyph = icon::Ethernet;
        t.series = Series::Orange;
        t.fullScale = 0;
        if (const NetStats* n = findNet(from.stats, device)) {
            t.title = n->name;
            t.detail = L"\u2191 " + fmtBitRate(n->sendBps * 8) + L"  \u2193 " + fmtBitRate(n->recvBps * 8);
            if (n->type == NetKind::WiFi) t.glyph = icon::Wifi;
        }
        if (const PerfSeries::Net* h = from.series.net(device.adapter)) t.history = &h->recv;
        return t;
    }

    DeviceHeading heading(const DeviceSource& from, const Device& device) const override {
        const NetStats* n = findNet(from.stats, device);
        return n ? DeviceHeading{n->name, n->description} : DeviceHeading{};
    }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device& device,
                                    const GraphOptions&) const override {
        std::vector<DeviceGraph> out;
        const PerfSeries::Net* h = from.series.net(device.adapter);
        if (!h) return out;
        out.push_back(graph(L"Throughput", GraphPlace::Main,
                            {{&h->recv, Series::Blue, L"Receive"}, {&h->send, Series::Orange, L"Send", false}}));
        out.back().fullScale = 0;
        out.back().leastScale = 100'000 / 8;   // 100 Kbps, in bytes
        out.back().format = [](float v) {
            return fmtBitRate((double)v * 8.0);
        };
        return out;
    }

    DeviceDetails details(const DeviceSource& from, const Device& device) const override {
        DeviceDetails d;
        const NetStats* n = findNet(from.stats, device);
        if (!n) return d;
        d.figure(L"Send", fmtBitRate(n->sendBps * 8), DeviceDetails::kWideFigure);
        d.figure(L"Receive", fmtBitRate(n->recvBps * 8), DeviceDetails::kWideFigure);
        d.row();
        d.figure(L"Sent since boot", fmtBytes(n->totalSent), DeviceDetails::kWideFigure);
        d.figure(L"Received since boot", fmtBytes(n->totalRecv), DeviceDetails::kWideFigure);
        d.fact(L"Adapter", n->description);
        d.fact(L"Connection type", n->kind);
        d.fact(L"SSID", n->ssid);
        d.fact(L"Signal strength", n->signalPct >= 0 ? format(L"%d%%", n->signalPct) : L"");
        d.fact(L"Link speed", n->linkSpeedBps ? fmtBitRate((double)n->linkSpeedBps) : L"");
        d.fact(L"IPv4 address", n->ipv4);
        d.fact(L"IPv6 address", n->ipv6);
        return d;
    }

    float usualDetailsHeight() const override { return 150; }
};

class GraphicsAdapter : public DeviceKind {
public:
    void list(const SystemStats& stats, std::vector<Device>& out) const override {
        int n = 0;
        for (const GpuStats& gpu : stats.gpus)
            out.push_back(Device{.type = DeviceType::Gpu, .ordinal = n++, .adapter = gpu.luid});
    }

    DeviceTile tile(const DeviceSource& from, const Device& device) const override {
        DeviceTile t;
        t.glyph = icon::Gpu;
        t.series = Series::Magenta;
        if (const GpuStats* g = findGpu(from.stats, device)) {
            t.title = title(device);
            t.detail = percent(g->usage) + (g->temperatureC >= 0 ? L"  " + celsius(g->temperatureC) : std::wstring()) +
                       L"  " + g->name;
        }
        if (const PerfSeries::Gpu* h = from.series.gpu(device.adapter)) t.history = &h->usage;
        return t;
    }

    DeviceHeading heading(const DeviceSource& from, const Device& device) const override {
        const GpuStats* g = findGpu(from.stats, device);
        return g ? DeviceHeading{title(device), g->name} : DeviceHeading{};
    }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device& device,
                                    const GraphOptions&) const override {
        std::vector<DeviceGraph> out;
        const PerfSeries::Gpu* h = from.series.gpu(device.adapter);
        if (!h) return out;
        out.push_back(graph(L"Utilization (busiest engine)", GraphPlace::Main, {{&h->usage, Series::Magenta, L"GPU"}}));
        const struct {
            const wchar_t* name;
            const Ring* ring;
        } engines[] = {{L"3D", &h->e3d},
                       {L"Copy", &h->copy},
                       {L"Video decode", &h->decode},
                       {L"Video encode", &h->encode},
                       {L"Video processing", &h->process},
                       {L"Compute", &h->compute}};
        for (const auto& e : engines) {
            out.push_back(graph(e.name, GraphPlace::Engines, {{e.ring, Series::Magenta}}));
            out.back().labels = false;
        }
        const auto [dedicated, shared] = graphScales(from, device);
        out.push_back(
            graph(L"Dedicated GPU memory", GraphPlace::Memory, {{&h->dedicatedPct, Series::Violet, L"Dedicated"}}));
        out.back().topLabel = fmtBytes(dedicated);
        out.push_back(graph(L"Shared GPU memory", GraphPlace::Memory, {{&h->sharedPct, Series::Aqua, L"Shared"}}));
        out.back().topLabel = fmtBytes(shared);
        return out;
    }

    std::array<u64, 2> graphScales(const DeviceSource& from, const Device& device) const override {
        const GpuStats* g = findGpu(from.stats, device);
        return g ? std::array<u64, 2>{g->dedicatedTotal, g->sharedTotal} : std::array<u64, 2>{};
    }

    DeviceDetails details(const DeviceSource& from, const Device& device) const override {
        DeviceDetails d;
        const GpuStats* g = findGpu(from.stats, device);
        if (!g) return d;
        d.figure(L"Utilization", percent(g->usage));
        d.figure(L"Dedicated memory", share(g->dedicatedUsed, g->dedicatedTotal), DeviceDetails::kWidestFigure);
        d.figure(L"Shared memory", share(g->sharedUsed, g->sharedTotal), DeviceDetails::kWidestFigure);
        if (g->temperatureC >= 0) d.figure(L"Temperature", celsius(g->temperatureC));
        if (g->fanRpm) d.figure(L"Fan", format(L"%u RPM", g->fanRpm));
        return d;
    }

    float usualDetailsHeight() const override { return 104; }

private:
    static std::wstring title(const Device& device) { return format(L"GPU %d", device.ordinal); }
    static std::wstring celsius(float degrees) { return fmtNumber(degrees, 0) + L" \u00B0C"; }
};

class Battery : public DeviceKind {
public:
    void list(const SystemStats& stats, std::vector<Device>& out) const override {
        if (stats.battery.present) out.push_back(Device{DeviceType::Battery});
    }

    DeviceTile tile(const DeviceSource& from, const Device&) const override {
        const BatteryStats& b = from.stats.battery;
        return {L"Battery",
                charge(b, L"charge unknown") + L"  " +
                    (b.charging ? L"charging"
                     : b.onAc   ? L"plugged in"
                                : L"on battery"),
                icon::Battery,
                &from.series.batteryPct,
                100,
                Series::Green};
    }

    DeviceHeading heading(const DeviceSource&, const Device&) const override { return {L"Battery", L""}; }

    std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device&, const GraphOptions&) const override {
        std::vector<DeviceGraph> out;
        out.push_back(graph(L"Charge", GraphPlace::Main, {{&from.series.batteryPct, Series::Green, L"Charge"}}));
        return out;
    }

    DeviceDetails details(const DeviceSource& from, const Device&) const override {
        const BatteryStats& b = from.stats.battery;
        const auto wattHours = [](u32 mWh) {
            return mWh ? fmtNumber(mWh / 1000.0, 1) + L" Wh" : std::wstring();
        };
        DeviceDetails d;
        d.figure(L"Charge", charge(b, L"unknown"));
        d.figure(L"Status",
                 b.charging ? L"Charging"
                 : b.onAc   ? L"Plugged in"
                            : L"On battery",
                 DeviceDetails::kWideFigure);
        if (b.rateMw)
            d.figure(b.rateMw > 0 ? L"Charge rate" : L"Discharge rate",
                     fmtNumber(std::abs(b.rateMw) / 1000.0, 1) + L" W", DeviceDetails::kWideFigure);
        if (b.secondsRemaining > 0 && !b.onAc)
            d.figure(L"Time remaining", fmtDurationShort(b.secondsRemaining), DeviceDetails::kWideFigure);
        d.fact(L"Design capacity", wattHours(b.designCapacityMwh));
        d.fact(L"Full charge capacity", wattHours(b.fullChargeCapacityMwh));
        if (b.designCapacityMwh && b.fullChargeCapacityMwh)
            d.fact(L"Battery health", percent(std::min(100.0, 100.0 * b.fullChargeCapacityMwh / b.designCapacityMwh)));
        d.fact(L"Cycle count", b.cycleCount ? format(L"%u", b.cycleCount) : L"");
        return d;
    }

    float usualDetailsHeight() const override { return 120; }

private:
    static std::wstring charge(const BatteryStats& b, const wchar_t* unknown) {
        return b.percent >= 0 ? percent(b.percent) : std::wstring(unknown);
    }
};

}   // namespace

const DeviceKind& deviceKind(DeviceType type) {
    static const Processor cpu;
    static const PhysicalMemory memory;
    static const PhysicalDisk disk;
    static const NetworkAdapter network;
    static const GraphicsAdapter gpu;
    static const Battery battery;
    switch (type) {
        case DeviceType::Cpu: break;
        case DeviceType::Memory: return memory;
        case DeviceType::Disk: return disk;
        case DeviceType::Network: return network;
        case DeviceType::Gpu: return gpu;
        case DeviceType::Battery: return battery;
    }
    return cpu;
}

std::vector<Device> listDevices(const SystemStats& stats) {
    std::vector<Device> out;
    for (DeviceType type : {DeviceType::Cpu, DeviceType::Memory, DeviceType::Disk, DeviceType::Network, DeviceType::Gpu,
                            DeviceType::Battery})
        deviceKind(type).list(stats, out);
    return out;
}

}   // namespace app
