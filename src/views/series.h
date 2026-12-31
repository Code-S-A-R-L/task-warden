// What the graphs are drawn from: rolling series of the figures of the machine, of its devices and of
// each process. (Not the record of which processes ran: that is tw::ProcessHistory.)
// Belongs to the UI thread, which puts every sample in.
#pragma once

#include <deque>
#include <memory>

#include "core/process.h"
#include "core/ring.h"

namespace app {

struct ProcSeries {
    static constexpr size_t kCap = 120;
    tw::Ring cpu{kCap}, mem{kCap}, io{kCap}, gpu{kCap};   // %, MB, bytes/s, %
    tw::u64 lastSeq = 0;
};

// Every ring holds one value for each stretch of time of secondsPerSlot(), the newest last, and all
// rings of the machine as a whole keep step: what lies the same number of slots back in two of them
// happened at the same time. For that,
//   - a sample fills as many slots as time has passed since the one before it. Its rates are averages
//     over just that time, so after a pause or a late sample the values are true as well;
//   - when the update speed changes, what is there is converted to the new length of a slot;
//   - a device that is not there gets zeros: a disk that is unplugged does nothing.
struct PerfSeries : std::enable_shared_from_this<PerfSeries> {
    static constexpr size_t kCap = 3600;   // slots: an hour at one update a second, half an hour at two a second

    // Graphs keep pointers to these rings between samples. So nothing here may move or go away
    // while a graph may still draw it: the per-device lists are deques that only ever grow (a
    // deque does not move what it holds when it grows), and a process's series is shared with
    // whoever is showing it, so it lives as long as that does. The entry of a device that has not
    // been seen for as long as the rings reach back is used again for the next new one.
    // Whoever keeps a pointer beyond the next sample takes one from share(), which keeps all of
    // this alive for as long as it is held.
    tw::Ring cpu{kCap}, cpuKernel{kCap};
    std::deque<tw::Ring> cores;
    tw::Ring memPct{kCap}, commitPct{kCap};
    struct Device {
        bool used = false;   // false: the entry waits for a new device
        bool seen = false;   // it was in the sample just put in
        size_t absent = 0;   // slots since it was last there
    };
    struct Disk : Device {
        tw::u32 index = 0;
        tw::Ring active{kCap}, read{kCap}, write{kCap};
        std::array<tw::Ring*, 3> rings() { return {&active, &read, &write}; }
    };
    struct Net : Device {
        tw::u64 luid = 0;
        tw::Ring send{kCap}, recv{kCap};
        std::array<tw::Ring*, 2> rings() { return {&send, &recv}; }
    };
    struct Gpu : Device {
        tw::u64 luid = 0;
        tw::Ring usage{kCap}, e3d{kCap}, copy{kCap}, decode{kCap}, encode{kCap}, process{kCap}, compute{kCap},
            dedicatedPct{kCap}, sharedPct{kCap},
            temperature{kCap};   // (process: scaling and colour conversion of video)
        std::array<tw::Ring*, 10> rings() {
            return {&usage, &e3d, &copy, &decode, &encode, &process, &compute, &dedicatedPct, &sharedPct, &temperature};
        }
    };
    std::deque<Disk> disks;
    std::deque<Net> nets;
    std::deque<Gpu> gpus;
    tw::Ring diskActiveMax{kCap};   // busiest disk, for the status bar
    tw::Ring netTotal{kCap};        // send + recv over all adapters (bytes/s)
    tw::Ring gpuMax{kCap};
    tw::Ring batteryPct{kCap};
    std::unordered_map<tw::ProcRef, std::shared_ptr<ProcSeries>, tw::ProcRefHash> procs;

    // `refreshMs`: the update speed in force (0: paused; the slots then keep their length).
    void push(const tw::Snapshot& s, int refreshMs);
    double secondsPerSlot() const { return slot_; }
    // Null: no such device (any more).
    Disk* disk(tw::u32 index);
    Net* net(tw::u64 luid);
    Gpu* gpu(tw::u64 luid);
    // null: nothing (any more) for that process
    std::shared_ptr<const ProcSeries> proc(const tw::ProcRef& process) const;
    // One of the rings in here, to keep. (A ring of a process's series: std::shared_ptr<const
    // tw::Ring>(series, &series->cpu) does the same.)
    std::shared_ptr<const tw::Ring> share(const tw::Ring& ring) const { return {weak_from_this().lock(), &ring}; }

private:
    void setSlot(double seconds);
    size_t slotsSince(double now);
    void pushSystem(const tw::SystemStats& sys, size_t slots);
    void pushDevices(const tw::SystemStats& sys, size_t slots);
    void pushProcesses(const tw::Snapshot& s, size_t slots);

    double slot_ = 1.0;
    double filledTo_ = 0;   // up to when (tw::monotonicSeconds) the slots are filled; 0: nothing yet
};

}   // namespace app
