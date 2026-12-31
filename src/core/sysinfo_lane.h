// The slow lane of the system sampler: everything that has to be asked of a Windows component, or of a
// device that may be asleep or failing, is gathered on a thread of its own. The sampler picks up the
// latest results and never waits for more; when a component hangs, the figures that come from it
// go stale and nothing else happens.
//
// What passes between the two threads is this header and nothing more: results that nobody changes any
// more once they are handed out, and a few flags.
#pragma once

#include "core/sysinfo.h"

#include <winioctl.h>

#include <condition_variable>

namespace tw {

// ---------------------------------------------------------------- results
// A drive, kept open so that its counters can be read at any time. Another drive that takes over the
// same number later is another DiskDevice with another id.
struct DiskDevice {
    u64 id = 0;
    Handle handle;
    DISK_PERFORMANCE baseline{};   // the counters when the drive was found
    bool haveBaseline = false;
};
struct FoundDisk {
    std::shared_ptr<const DiskDevice> device;
    DiskStats facts;   // everything but the rates
};
struct AdapterAddresses {
    std::wstring v4, v6;
};
using AddressMap = std::unordered_map<u64, AdapterAddresses>;   // by interface LUID
struct WifiLink {
    GUID adapter{};
    std::wstring ssid;
    int signalPct = -1;
};
struct BatteryHealth {
    u32 designCapacityMwh = 0, fullChargeCapacityMwh = 0, cycleCount = 0;
};
struct GpuFigures {
    std::vector<GpuStats> adapters;
    std::unordered_map<u32, ProcGpu> perProcess;   // by process id
};

// Cheap to copy: each list is shared and immutable. None of the pointers is ever null.
struct SlowResults {
    std::shared_ptr<const std::vector<FoundDisk>> disks = std::make_shared<const std::vector<FoundDisk>>();
    std::shared_ptr<const AddressMap> addresses = std::make_shared<const AddressMap>();
    std::shared_ptr<const std::vector<WifiLink>> wifi = std::make_shared<const std::vector<WifiLink>>();
    std::shared_ptr<const GpuFigures> gpu = std::make_shared<const GpuFigures>();
    BatteryHealth battery;
    double clockPct = -1;   // the processor's speed in percent of its base speed; -1 = not known
};

// ---------------------------------------------------------------- the lane
class SlowLane {
public:
    // Starts looking for drives and adapter addresses at once. Without a thread to be had the results stay empty.
    SlowLane();
    // Waits kStopMs at most. A thread that is inside a component that does not answer is let go of: it has
    // everything it uses to itself and ends on its own, should the component ever return.
    ~SlowLane();
    SlowLane(const SlowLane&) = delete;
    SlowLane& operator=(const SlowLane&) = delete;

    SlowResults results() const;
    // Asks for another cycle (one more, however often it is asked while the lane is busy).
    void kick();

    // What the sampler has seen of the hardware: the services for it are only contacted when it is there.
    void noteHardware(bool wifiAdapter, bool battery);
    // GPU figures and clock speed: whether the performance counters and the graphics kernel are used at all.
    void enableCounters(bool on);
    bool countersEnabled() const;

    // Both wait `timeoutMs` at most, and not at all without a lane.
    bool waitForDiscovery(u32 timeoutMs);   // drives and addresses have been looked for once
    bool collectOnce(u32 timeoutMs);        // see SystemSampler::collectSlowOnce

private:
    static constexpr u32 kStopMs = 2000;
    struct State;   // what both sides use, under its lock
    class Work;     // what only the lane's thread uses
    static void threadMain(std::shared_ptr<State> state);
    std::shared_ptr<State> state_;
    std::thread thread_;
};

}   // namespace tw
