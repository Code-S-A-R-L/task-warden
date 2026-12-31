#include "views/series.h"

#include <cmath>

namespace app {

using namespace tw;

namespace {

void fill(Ring& ring, float value, size_t slots) {
    for (size_t i = 0; i < slots; ++i)
        ring.push(value);
}

float percentOf(u64 part, u64 whole) {
    return whole ? (float)(100.0 * (double)part / (double)whole) : 0.f;
}

// Converts a ring from slots of `from` seconds to slots of `to`: each new value is the average over
// the time it stands for. `scratch` has room for `capacity` values; nothing is allocated here.
void convert(Ring& ring, size_t capacity, double from, double to, std::vector<float>& scratch) {
    const size_t have = ring.size();
    if (!have) return;
    const size_t want = std::clamp((size_t)std::llround((double)have * from / to), (size_t)1, capacity);
    for (size_t slot = 0; slot < want; ++slot) {
        // Counted from the newest back: this slot covers the old ones from `begin` to `end`.
        const double begin = (double)slot * to / from, end = std::min((double)have, (double)(slot + 1) * to / from);
        double sum = 0, weight = 0;
        for (size_t k = (size_t)begin; k < have && (double)k < end; ++k) {
            const double part = std::min(end, (double)(k + 1)) - std::max(begin, (double)k);
            sum += part * ring.at(have - 1 - k);
            weight += part;
        }
        scratch[slot] = weight > 0 ? (float)(sum / weight) : ring.at(0);
    }
    ring.clear();
    for (size_t slot = want; slot-- > 0;)
        ring.push(scratch[slot]);
}

template <class D, class Is>
D* find(std::deque<D>& devices, Is is) {
    for (D& d : devices)
        if (d.used && is(d)) return &d;
    return nullptr;
}

// The entry for a device that was not known: one that is free, or a new one at the end.
template <class D>
D& addDevice(std::deque<D>& devices) {
    for (D& d : devices) {
        if (d.used) continue;
        for (Ring* ring : d.rings())
            *ring = Ring(PerfSeries::kCap);
        d.used = true;
        return d;
    }
    devices.emplace_back();
    devices.back().used = true;
    return devices.back();
}

// After the devices of a sample have been put in: the others get zeros, and one that has nothing else
// left in its rings is given up.
template <class D>
void closeSample(std::deque<D>& devices, size_t slots) {
    for (D& d : devices) {
        if (d.used && d.seen) {
            d.absent = 0;
        } else if (d.used) {
            for (Ring* ring : d.rings())
                fill(*ring, 0.f, slots);
            d.absent += slots;
            if (d.absent >= PerfSeries::kCap) {
                d.used = false;
                for (Ring* ring : d.rings())
                    *ring = Ring(1);   // (a graph may still point at it: it stays, but small)
            }
        }
        d.seen = false;
    }
}

}   // namespace

PerfSeries::Disk* PerfSeries::disk(u32 index) {
    return find(disks, [&](const Disk& d) { return d.index == index; });
}

PerfSeries::Net* PerfSeries::net(u64 luid) {
    return find(nets, [&](const Net& n) { return n.luid == luid; });
}

PerfSeries::Gpu* PerfSeries::gpu(u64 luid) {
    return find(gpus, [&](const Gpu& g) { return g.luid == luid; });
}

std::shared_ptr<const ProcSeries> PerfSeries::proc(const ProcRef& process) const {
    const auto it = procs.find(process);
    return it == procs.end() ? nullptr : it->second;
}

void PerfSeries::setSlot(double seconds) {
    if (std::abs(seconds - slot_) < 0.001) return;
    std::vector<float> scratch(kCap);   // (the one thing that can fail, before anything is changed)
    const double from = std::exchange(slot_, seconds);
    auto all = [&](Ring& ring) {
        convert(ring, kCap, from, seconds, scratch);
    };
    for (Ring* ring : {&cpu, &cpuKernel, &memPct, &commitPct, &diskActiveMax, &netTotal, &gpuMax, &batteryPct})
        all(*ring);
    for (Ring& ring : cores)
        all(ring);
    auto devices = [&](auto& list) {
        for (auto& d : list) {
            if (!d.used) continue;
            for (Ring* ring : d.rings())
                all(*ring);
            d.absent = (size_t)((double)d.absent * from / seconds);
        }
    };
    devices(disks);
    devices(nets);
    devices(gpus);
    for (auto& [process, p] : procs)
        for (Ring* ring : {&p->cpu, &p->mem, &p->io, &p->gpu})
            convert(*ring, ProcSeries::kCap, from, seconds, scratch);
}

// How many slots a sample taken `now` fills. None for one that comes well before the next is due
// ("Refresh now"): the next regular one stands for that time.
size_t PerfSeries::slotsSince(double now) {
    if (!filledTo_) {
        filledTo_ = now;
        return 1;
    }
    const double due = (now - filledTo_) / slot_;
    if (due < 0.5) return 0;
    const double slots = std::floor(due + 0.5);
    // Samples come a little later than asked for, every time. A part of what is left over is
    // forgotten with each one; otherwise it would add up to a slot that no sample belongs to.
    filledTo_ += slot_ * (slots + 0.1 * (due - slots));
    return (size_t)std::min(slots, (double)kCap);
}

void PerfSeries::push(const Snapshot& s, int refreshMs) {
    // The first snapshot has no previous sample to diff against: its rates are all zero and
    // would plot a false dip at the start of every graph.
    if (s.interval <= 0) return;
    if (refreshMs > 0) setSlot(refreshMs / 1000.0);
    const size_t slots = slotsSince(s.monotonic);
    pushSystem(s.sys, slots);
    pushDevices(s.sys, slots);
    // (otherwise the kernel gave no list this time, which does not mean that nothing runs)
    if (s.valid) pushProcesses(s, slots);
}

void PerfSeries::pushSystem(const SystemStats& sys, size_t slots) {
    fill(cpu, sys.cpu.usage, slots);
    fill(cpuKernel, sys.cpu.kernel, slots);
    while (cores.size() < sys.cpu.coreUsage.size())
        cores.emplace_back(kCap);
    for (size_t i = 0; i < cores.size(); ++i)
        fill(cores[i], i < sys.cpu.coreUsage.size() ? sys.cpu.coreUsage[i] : 0.f, slots);
    fill(memPct, sys.mem.usedPct, slots);
    fill(commitPct, percentOf(sys.mem.commitUsed, sys.mem.commitLimit), slots);
    // A battery that does not say how full it is, for a moment or at all, is as full as it last said.
    fill(batteryPct, sys.battery.percent >= 0 ? (float)sys.battery.percent : batteryPct.back(), slots);
}

void PerfSeries::pushDevices(const SystemStats& sys, size_t slots) {
    float busiest = 0;
    for (const DiskStats& d : sys.disks) {
        Disk* h = disk(d.index);
        if (!h) {
            h = &addDevice(disks);
            h->index = d.index;
        }
        h->seen = true;
        fill(h->active, d.activePct, slots);
        fill(h->read, (float)d.readBps, slots);
        fill(h->write, (float)d.writeBps, slots);
        busiest = std::max(busiest, d.activePct);
    }
    closeSample(disks, slots);
    fill(diskActiveMax, busiest, slots);

    double total = 0;
    for (const NetStats& n : sys.nets) {
        Net* h = net(n.luid);
        if (!h) {
            h = &addDevice(nets);
            h->luid = n.luid;
        }
        h->seen = true;
        fill(h->send, (float)n.sendBps, slots);
        fill(h->recv, (float)n.recvBps, slots);
        total += n.sendBps + n.recvBps;
    }
    closeSample(nets, slots);
    fill(netTotal, (float)total, slots);

    float highest = 0;
    for (const GpuStats& g : sys.gpus) {
        Gpu* h = gpu(g.luid);
        if (!h) {
            h = &addDevice(gpus);
            h->luid = g.luid;
        }
        h->seen = true;
        fill(h->usage, g.usage, slots);
        fill(h->e3d, g.engine3D, slots);
        fill(h->copy, g.engineCopy, slots);
        fill(h->decode, g.engineVideoDecode, slots);
        fill(h->encode, g.engineVideoEncode, slots);
        fill(h->process, g.engineVideoProcessing, slots);
        fill(h->compute, g.engineCompute, slots);
        fill(h->dedicatedPct, percentOf(g.dedicatedUsed, g.dedicatedTotal), slots);
        fill(h->sharedPct, percentOf(g.sharedUsed, g.sharedTotal), slots);
        fill(h->temperature, std::max(0.f, g.temperatureC), slots);
        highest = std::max(highest, g.usage);
    }
    closeSample(gpus, slots);
    fill(gpuMax, highest, slots);
}

void PerfSeries::pushProcesses(const Snapshot& s, size_t slots) {
    const size_t n = std::min(slots, ProcSeries::kCap);
    for (const ProcRow& r : s.procs) {
        // The history is made before its place in the list is: when there is no memory for one of the
        // two, the list has no entry without a history in it for the sweep below to fall over.
        auto found = procs.find(r.ref());
        if (found == procs.end()) found = procs.emplace(r.ref(), std::make_shared<ProcSeries>()).first;
        ProcSeries& h = *found->second;
        fill(h.cpu, r.cpu, n);
        fill(h.mem, (float)((double)r.privateWs / 1048576.0), n);
        fill(h.io, r.ioReadRate + r.ioWriteRate, n);
        fill(h.gpu, r.gpu, n);
        h.lastSeq = s.seq;
    }
    // Processes that have gone: looked for now and then, and not dropped at the first sample they
    // are missing from.
    constexpr u64 kEvery = 8;
    if (s.seq % kEvery == 0) std::erase_if(procs, [&](const auto& p) { return p.second->lastSeq + kEvery < s.seq; });
}

}   // namespace app
