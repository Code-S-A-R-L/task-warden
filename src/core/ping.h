// Round-trip time to a host, measured with ICMP echo ("ping") every few seconds on a thread of its
// own: looking the name up and waiting for an answer can each take seconds, and neither may hold
// anything else up. Nothing is sent unless start() has been called.
#pragma once

#include <array>

#include "core/common.h"

namespace tw {

// The network as the measurement sees it. The one Pinger uses by itself is Windows' own: its name
// look-up and its ICMP functions. A test gives its own and needs neither a network nor real time.
// One object serves one measurement, and is only ever used by that measurement's thread.
class PingNetwork {
public:
    enum class Outcome : u8 {
        Ok,
        Failed,        // the network's answer is no: the name is not known, the host did not answer
        Unavailable,   // this computer could not even ask: no ICMP or socket functions, no memory, no handles
    };
    virtual ~PingNetwork() = default;
    // Looks the host up and keeps its address for echo(). `address`: the same as text.
    virtual Outcome lookUp(const std::wstring& host, std::wstring& address) = 0;
    // One echo to that address, with its round trip in milliseconds.
    virtual Outcome echo(u32& ms) = 0;
    // How long a second of waiting lasts, in seconds. A test makes it short.
    virtual double secondLength() const { return 1.0; }
};

// Safe to use from any thread.
class Pinger {
public:
    enum class State : u8 {
        Off,           // not started
        Waiting,       // started; no result yet
        Ok,            // an answer came: see milliseconds()
        NoAnswer,      // the host did not answer in time
        NoAddress,     // the name could not be looked up
        Unavailable,   // this computer cannot ping: no ICMP interface, or no thread, memory or handle to do it with
    };

    // `network` makes the network each measurement uses; none given: Windows' own.
    explicit Pinger(std::function<std::unique_ptr<PingNetwork>()> network = {});
    ~Pinger();
    Pinger(const Pinger&) = delete;
    Pinger& operator=(const Pinger&) = delete;

    // Starts measuring `host` (a name or an address), or changes the host. One echo every
    // `intervalSeconds`. Empty host: stop. False when Windows has no thread for the measurement:
    // nothing is measured then, and state() is Unavailable. Calling it again tries again. Never blocks.
    bool start(const std::wstring& host, u32 intervalSeconds = 5);
    void stop();
    std::wstring host() const;   // the one being measured; empty when none is

    State state() const;
    u32 milliseconds() const;       // the latest answer's round trip; 0 before there is one
    std::wstring address() const;   // the address the name resolved to, as text; empty before it has

    // What became of the latest echoes to the host being measured, the oldest first: one entry for each time
    // an answer was asked for (not for the times this computer could not ask at all).
    struct Echo {
        bool answered = false;   // false: no answer in time, or the name could not be looked up
        u32 ms = 0;              // the round trip of one that was answered
    };
    static constexpr size_t kHistory = 32;
    struct History {
        std::array<Echo, kHistory> echoes{};
        size_t count = 0;
    };
    History history() const;

private:
    struct Measurement;   // one host, from start() to stop()
    std::shared_ptr<Measurement> current() const;
    void replace(std::shared_ptr<Measurement> next, bool failed);

    mutable std::mutex mu_;                  // guards the members below, not what they point at
    std::shared_ptr<Measurement> current_;   // shared with its thread, which may outlive this object for a moment
    std::shared_ptr<Measurement> last_;      // the one stopped most recently
    bool failed_ = false;                    // start() had no thread or no memory for a measurement
    std::function<std::unique_ptr<PingNetwork>()> network_;
};

}   // namespace tw
