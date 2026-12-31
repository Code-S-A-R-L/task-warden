#include "core/ping.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
// clang-format on

#include <condition_variable>

#include "core/resilience.h"

namespace tw {

namespace {

constexpr DWORD kTimeoutMs = 2000;       // how long an echo waits for its answer
constexpr double kLookupEvery = 300.0;   // seconds: a name is looked up again this often (addresses change)
// seconds after a look-up that failed: the first, the second, every later one
constexpr double kLookupRetry[] = {5.0, 30.0, 300.0};
constexpr DWORD kEndWaitMs = 500;   // how long the destructor waits for the thread before it lets it go

class IcmpHandle {
public:
    IcmpHandle() = default;
    IcmpHandle(const IcmpHandle&) = delete;
    IcmpHandle& operator=(const IcmpHandle&) = delete;
    ~IcmpHandle() { reset(); }
    HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = INVALID_HANDLE_VALUE) noexcept {
        if (h_ != INVALID_HANDLE_VALUE) IcmpCloseHandle(h_);
        h_ = h;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

// Whether an echo that failed was turned down by the network (no answer, no route, a router that
// says no) rather than by this computer. Without a connection Windows says "general failure".
bool networkSaidNo(DWORD error) {
    if (error == ERROR_NETWORK_UNREACHABLE || error == ERROR_HOST_UNREACHABLE) return true;
    if (error == IP_NO_RESOURCES || error == IP_HW_ERROR || error == IP_BUF_TOO_SMALL) return false;
    return error > IP_STATUS_BASE && error <= IP_GENERAL_FAILURE;
}

// Windows' name look-up and ICMP functions.
class WindowsPingNetwork final : public PingNetwork {
public:
    WindowsPingNetwork() : libraries_(haveDll(L"iphlpapi.dll") && haveDll(L"ws2_32.dll")) {}
    ~WindowsPingNetwork() override {
        if (sockets_) WSACleanup();
    }
    WindowsPingNetwork(const WindowsPingNetwork&) = delete;
    WindowsPingNetwork& operator=(const WindowsPingNetwork&) = delete;

    // IPv4 when the host has such an address, else IPv6.
    Outcome lookUp(const std::wstring& host, std::wstring& address) override {
        if (!libraries_) return Outcome::Unavailable;
        if (!sockets_) {
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return Outcome::Unavailable;
            sockets_ = true;
        }
        ADDRINFOW hints{};
        hints.ai_socktype = SOCK_DGRAM;
        ADDRINFOW* found = nullptr;
        const int error = GetAddrInfoW(host.c_str(), nullptr, &hints, &found);
        const std::unique_ptr<ADDRINFOW, decltype(&FreeAddrInfoW)> list(found, &FreeAddrInfoW);
        if (error != 0) {
            const bool local = error == WSA_NOT_ENOUGH_MEMORY || error == WSANOTINITIALISED ||
                               error == WSASYSNOTREADY || error == WSAENETDOWN;
            return local ? Outcome::Unavailable : Outcome::Failed;
        }
        const ADDRINFOW* pick = nullptr;
        for (const ADDRINFOW* a = list.get(); a; a = a->ai_next) {
            if (a->ai_family == AF_INET && a->ai_addrlen >= sizeof(sockaddr_in)) {
                pick = a;
                break;
            }
            if (a->ai_family == AF_INET6 && a->ai_addrlen >= sizeof(sockaddr_in6) && !pick) pick = a;
        }
        if (!pick) return Outcome::Failed;
        wchar_t text[INET6_ADDRSTRLEN] = L"";
        const bool v6 = pick->ai_family == AF_INET6;
        if (v6) {
            memcpy(&v6_, pick->ai_addr, sizeof(v6_));
            InetNtopW(AF_INET6, &v6_.sin6_addr, text, _countof(text));
        } else {
            sockaddr_in v4{};
            memcpy(&v4, pick->ai_addr, sizeof(v4));
            v4_ = v4.sin_addr;
            InetNtopW(AF_INET, &v4_, text, _countof(text));
        }
        if (v6 != isV6_) icmp_.reset();   // (the two kinds of address have an ICMP handle each)
        isV6_ = v6;
        address = text;
        return Outcome::Ok;
    }

    Outcome echo(u32& ms) override {
        if (!libraries_) return Outcome::Unavailable;
        if (!icmp_) icmp_.reset(isV6_ ? Icmp6CreateFile() : IcmpCreateFile());
        if (!icmp_) return Outcome::Unavailable;
        const DWORD error = isV6_ ? echo6(ms) : echo4(ms);
        if (error == NO_ERROR) return Outcome::Ok;
        if (networkSaidNo(error)) return Outcome::Failed;
        icmp_.reset();   // whatever went wrong on this side, the next echo starts from a new handle
        return Outcome::Unavailable;
    }

private:
    // What Windows' own ping sends: nothing in it says which program it comes from.
    static constexpr char kPayload[] = "abcdefghijklmnopqrstuvwabcdefghi";
    static constexpr WORD kPayloadSize = sizeof(kPayload) - 1;
    static constexpr size_t kErrorRoom = 8;   // an ICMP error message, as the documentation asks
    // an I/O status block, which the IPv6 call keeps in the same buffer
    static constexpr size_t kStatusBlockRoom = 16;

    // Both return NO_ERROR with the round trip, or what stood in the way.
    DWORD echo4(u32& ms) {
        alignas(ICMP_ECHO_REPLY) u8 buffer[sizeof(ICMP_ECHO_REPLY) + kPayloadSize + kErrorRoom]{};
        if (IcmpSendEcho(icmp_.get(), v4_.S_un.S_addr, const_cast<char*>(kPayload), kPayloadSize, nullptr, buffer,
                         sizeof(buffer), kTimeoutMs) == 0)
            return failure();
        ICMP_ECHO_REPLY reply;
        memcpy(&reply, buffer, sizeof(reply));
        if (reply.Status == IP_SUCCESS) ms = reply.RoundTripTime;
        return reply.Status;
    }
    DWORD echo6(u32& ms) {
        alignas(ICMPV6_ECHO_REPLY)
            u8 buffer[sizeof(ICMPV6_ECHO_REPLY) + kPayloadSize + kErrorRoom + kStatusBlockRoom]{};
        sockaddr_in6 from{};
        from.sin6_family = AF_INET6;   // any address of ours
        sockaddr_in6 to = v6_;
        if (Icmp6SendEcho2(icmp_.get(), nullptr, nullptr, nullptr, &from, &to, const_cast<char*>(kPayload),
                           kPayloadSize, nullptr, buffer, sizeof(buffer), kTimeoutMs) == 0)
            return failure();
        if (Icmp6ParseReplies(buffer, sizeof(buffer)) == 0) return failure();
        ICMPV6_ECHO_REPLY reply;
        memcpy(&reply, buffer, sizeof(reply));
        if (reply.Status == IP_SUCCESS) ms = reply.RoundTripTime;
        return reply.Status;
    }
    static DWORD failure() {
        const DWORD error = GetLastError();
        return error == NO_ERROR ? DWORD(IP_REQ_TIMED_OUT) : error;
    }

    const bool libraries_;
    bool sockets_ = false;
    bool isV6_ = false;
    IN_ADDR v4_{};
    sockaddr_in6 v6_{};
    IcmpHandle icmp_;
};

}   // namespace

struct Pinger::Measurement {
    mutable std::mutex mu;
    std::condition_variable cv;
    const std::wstring host;
    u32 intervalSeconds = 5;
    bool stop = false, ended = false;
    State state = State::Waiting;
    u32 ms = 0;
    std::wstring address;
    Echo past[kHistory];   // a ring: the oldest is at pastNext once it is full
    size_t pastCount = 0, pastNext = 0;

    Measurement(std::wstring name, u32 interval) : host(std::move(name)), intervalSeconds(interval) {}

    void run(const std::function<std::unique_ptr<PingNetwork>()>& makeNetwork);   // the thread
    void rounds(PingNetwork& network);
    bool waitFor(double seconds);
    void report(State s, u32 roundTrip, const std::wstring& where);
};

// Waits, or returns false at once when the measurement is to end.
bool Pinger::Measurement::waitFor(double seconds) {
    std::unique_lock lk(mu);
    cv.wait_for(lk, std::chrono::duration<double>(seconds), [&] { return stop; });
    return !stop;
}

void Pinger::Measurement::report(State s, u32 roundTrip, const std::wstring& where) {
    std::lock_guard lk(mu);
    state = s;
    ms = roundTrip;
    address = where;
    if (s != State::Ok && s != State::NoAnswer && s != State::NoAddress) return;   // nothing was asked
    past[pastNext] = Echo{s == State::Ok, roundTrip};
    pastNext = (pastNext + 1) % kHistory;
    pastCount = std::min(pastCount + 1, kHistory);
}

void Pinger::Measurement::rounds(PingNetwork& network) {
    using Outcome = PingNetwork::Outcome;
    const double second = network.secondLength();
    std::wstring where;
    double lookUpAt = -1e9;   // when the name is due to be looked up (again)
    size_t failures = 0;      // look-ups in a row that found nothing
    Outcome found = Outcome::Failed;
    for (;;) {
        u32 interval = 0;
        {
            std::lock_guard lk(mu);
            if (stop) return;
            interval = intervalSeconds;
        }
        const double now = monotonicSeconds();
        if (now >= lookUpAt) {
            where.clear();
            found = network.lookUp(host, where);
            failures = found == Outcome::Ok ? 0 : failures + 1;
            // A name that is not known now is hardly known a second later: ask less and less often.
            const double again =
                !failures ? kLookupEvery
                          : kLookupRetry[failures < _countof(kLookupRetry) ? failures - 1 : _countof(kLookupRetry) - 1];
            lookUpAt = monotonicSeconds() + again * second;
        }
        State s = found == Outcome::Unavailable ? State::Unavailable : State::NoAddress;
        u32 roundTrip = 0;
        if (found == Outcome::Ok) {
            const Outcome answered = network.echo(roundTrip);
            s = answered == Outcome::Ok       ? State::Ok
                : answered == Outcome::Failed ? State::NoAnswer
                                              : State::Unavailable;
            if (s != State::Ok) roundTrip = 0;
        }
        report(s, roundTrip, where);
        heartbeat();
        if (!waitFor(interval * second)) return;
    }
}

void Pinger::Measurement::run(const std::function<std::unique_ptr<PingNetwork>()>& makeNetwork) {
    setThreadRole(ThreadRole::Background);
    for (;;) {
        try {
            SetThreadDescription(GetCurrentThread(), (std::wstring(product::kName) + L" ping").c_str());
            const std::unique_ptr<PingNetwork> network =
                makeNetwork ? makeNetwork() : std::make_unique<WindowsPingNetwork>();
            rounds(*network);
            break;
        } catch (...) {
            // Out of memory: say that nothing can be measured now, and begin again later.
            {
                std::lock_guard lk(mu);
                state = State::Unavailable;
                ms = 0;
                address.clear();
            }
            if (!waitFor(kLookupRetry[0])) break;
        }
    }
    {
        std::lock_guard lk(mu);
        ended = true;
    }
    cv.notify_all();
}

Pinger::Pinger(std::function<std::unique_ptr<PingNetwork>()> network) : network_(std::move(network)) {}

Pinger::~Pinger() {
    stop();
    // The thread ends by itself, at the latest when the look-up or the echo under way returns. It is
    // given a moment, so that a program that is about to end does not end underneath it; it holds
    // everything it uses, so it can also be left behind.
    if (!last_) return;
    std::unique_lock lk(last_->mu);
    last_->cv.wait_for(lk, std::chrono::milliseconds(kEndWaitMs), [&] { return last_->ended; });
}

std::shared_ptr<Pinger::Measurement> Pinger::current() const {
    std::lock_guard lk(mu_);
    return current_;
}

bool Pinger::start(const std::wstring& host, u32 intervalSeconds) {
    if (host.empty()) {
        stop();
        return true;
    }
    const u32 interval = std::clamp<u32>(intervalSeconds, 1, 3600);
    if (const auto running = current()) {
        std::lock_guard lk(running->mu);
        if (running->host == host && !running->stop) {
            running->intervalSeconds = interval;
            return true;
        }
    }
    // Another host gets a measurement, and a thread, of its own: the one for the former host may be
    // held up for many seconds by a look-up that nobody is interested in any more.
    std::shared_ptr<Measurement> next;
    try {
        next = std::make_shared<Measurement>(host, interval);
        std::thread([next, network = network_] { next->run(network); }).detach();
    } catch (const std::exception&) {   // no thread to be had, or no memory
        next.reset();
    }
    const bool started = next != nullptr;
    replace(std::move(next), !started);
    return started;
}

void Pinger::stop() {
    replace(nullptr, false);
}

// Puts `next` (or nothing) in the place of the present measurement and tells that one to end.
void Pinger::replace(std::shared_ptr<Measurement> next, bool failed) {
    std::shared_ptr<Measurement> was;
    {
        std::lock_guard lk(mu_);
        was = std::exchange(current_, std::move(next));
        failed_ = failed;
        if (was) last_ = was;
    }
    if (!was) return;
    {
        std::lock_guard lk(was->mu);
        was->stop = true;
    }
    was->cv.notify_all();
}

std::wstring Pinger::host() const {
    const auto m = current();
    return m ? m->host : std::wstring();
}

Pinger::State Pinger::state() const {
    std::shared_ptr<Measurement> m;
    {
        std::lock_guard lk(mu_);
        if (!current_) return failed_ ? State::Unavailable : State::Off;
        m = current_;
    }
    std::lock_guard lk(m->mu);
    return m->state;
}

u32 Pinger::milliseconds() const {
    const auto m = current();
    if (!m) return 0;
    std::lock_guard lk(m->mu);
    return m->ms;
}

std::wstring Pinger::address() const {
    const auto m = current();
    if (!m) return {};
    std::lock_guard lk(m->mu);
    return m->address;
}

Pinger::History Pinger::history() const {
    History h;
    const auto m = current();
    if (!m) return h;
    std::lock_guard lk(m->mu);
    h.count = m->pastCount;
    const size_t oldest = (m->pastNext + kHistory - m->pastCount) % kHistory;
    for (size_t i = 0; i < h.count; ++i)
        h.echoes[i] = m->past[(oldest + i) % kHistory];
    return h;
}

}   // namespace tw
