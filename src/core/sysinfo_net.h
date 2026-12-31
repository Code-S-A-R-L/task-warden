// The counters of the network adapters, read on a thread of their own.
//
// Windows answers the question for them inside its network drivers, and an adapter that is not a piece of
// hardware (a virtual switch, a VPN) may ask a program for its answer. On a machine whose processors are
// all taken, that program does not get its turn, and the question does not come back for seconds. So the
// sampler never asks it: it takes what was read last and asks for the next reading, and when that does not
// come, the adapters' figures stay as they were and everything else goes on.
#pragma once

#include "core/sysinfo.h"
#include "core/sysinfo_lane.h"

namespace tw {

class NetCounters {
public:
    // Starts its thread with the first request. Without a thread to be had there are no adapters.
    NetCounters();
    // Waits kStopMs at most. A thread that is inside a driver that does not answer is let go of: it has
    // everything it uses to itself and ends on its own, should the driver ever return.
    ~NetCounters();
    NetCounters(const NetCounters&) = delete;
    NetCounters& operator=(const NetCounters&) = delete;

    // The adapters as they were read last, with the rates between that reading and the one before it.
    // Never null; empty until there is a reading.
    std::shared_ptr<const std::vector<NetStats>> latest() const;
    // As of that reading: there is Wi-Fi hardware, connected or not.
    bool sawWifiAdapter() const;
    // Asks for another reading, to be told with these addresses and Wi-Fi links (one more, however often it
    // is asked while a reading is under way).
    void request(std::shared_ptr<const AddressMap> addresses, std::shared_ptr<const std::vector<WifiLink>> wifi);
    // Waits for the first reading, `timeoutMs` at most; false: there is none yet.
    bool waitForFirst(u32 timeoutMs);

private:
    static constexpr u32 kStopMs = 500;
    struct State;   // what both sides use, under its lock
    static void threadMain(std::shared_ptr<State> state);
    std::shared_ptr<State> state_;
    std::thread thread_;
    bool tried_ = false;   // (the requesting thread's alone)
};

}   // namespace tw
