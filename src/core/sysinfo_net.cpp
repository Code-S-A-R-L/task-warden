#include "core/sysinfo_net.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
// clang-format on

#include "core/resilience_resources.h"

namespace tw {

namespace {

struct MibTableFree {
    void operator()(void* table) const { FreeMibTable(table); }
};

// Nothing for interfaces that are not shown.
std::optional<NetKind> netKind(IFTYPE type, bool hardware) {
    switch (type) {
        case IF_TYPE_ETHERNET_CSMACD: return hardware ? NetKind::Ethernet : NetKind::VirtualEthernet;
        case IF_TYPE_IEEE80211:
            // Wi-Fi Direct and similar virtual radios report as 802.11 without being real hardware.
            if (!hardware) return std::nullopt;
            return NetKind::WiFi;
        case IF_TYPE_WWANPP:
        case IF_TYPE_WWANPP2: return NetKind::Cellular;
        case IF_TYPE_PPP:
        case IF_TYPE_PROP_VIRTUAL: return NetKind::Vpn;
        default: return std::nullopt;
    }
}

int listOrder(NetKind kind) {
    switch (kind) {
        case NetKind::Ethernet: return 0;
        case NetKind::WiFi: return 1;
        case NetKind::Cellular: return 2;
        default: return 3;   // virtual ones, by name among each other
    }
}

// What the reading before this one said of an adapter, and when it was taken. The thread's alone.
struct NetReading {
    u64 in = 0, out = 0;
    bool seen = false;
};
struct Before {
    std::unordered_map<u64, NetReading> adapters;   // by interface LUID
    double at = 0;                                  // monotonicSeconds(); 0: there was none
};

// One reading. False: Windows gave no table (the list is then left as it was).
bool readAdapters(Before& before, const AddressMap& addresses, const std::vector<WifiLink>& wifi,
                  std::vector<NetStats>& out, bool& sawWifi) {
    MIB_IF_TABLE2* raw = nullptr;
    if (GetIfTable2(&raw) != NO_ERROR || !raw) return false;
    const std::unique_ptr<MIB_IF_TABLE2, MibTableFree> table(raw);
    const double now = monotonicSeconds();
    const double dt = before.at > 0 ? now - before.at : 0;
    before.at = now;
    sawWifi = false;
    for (auto& [luid, reading] : before.adapters)
        reading.seen = false;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        const bool hardware = row.InterfaceAndOperStatusFlags.HardwareInterface;
        if (row.Type == IF_TYPE_IEEE80211 && hardware) sawWifi = true;
        if (row.OperStatus != IfOperStatusUp) continue;
        const std::optional<NetKind> kind = netKind(row.Type, hardware);
        if (!kind || !row.Alias[0]) continue;
        const auto address = addresses.find(row.InterfaceLuid.Value);
        const bool hasAddress =
            address != addresses.end() && (!address->second.v4.empty() || !address->second.v6.empty());
        // Virtual adapters only count when they actually carry an address (drops WAN miniports, switch extensions).
        if (!hardware && (!hasAddress || startsWithI(row.Description, L"WAN Miniport"))) continue;
        NetStats ns;
        ns.luid = row.InterfaceLuid.Value;
        ns.name = row.Alias;
        ns.description = row.Description;
        ns.type = *kind;
        ns.kind = netKindName(*kind);
        ns.linkSpeedBps = std::max(row.TransmitLinkSpeed, row.ReceiveLinkSpeed);
        ns.totalSent = row.OutOctets;
        ns.totalRecv = row.InOctets;
        const auto [it, isNew] = before.adapters.try_emplace(ns.luid);
        NetReading& was = it->second;
        if (!isNew && dt > 0 && row.InOctets >= was.in && row.OutOctets >= was.out) {
            ns.recvBps = static_cast<double>(row.InOctets - was.in) / dt;
            ns.sendBps = static_cast<double>(row.OutOctets - was.out) / dt;
        }
        was = {row.InOctets, row.OutOctets, true};
        if (hasAddress) {
            ns.ipv4 = address->second.v4;
            ns.ipv6 = address->second.v6;
        }
        if (*kind == NetKind::WiFi) {
            for (const WifiLink& w : wifi) {
                if (!IsEqualGUID(w.adapter, row.InterfaceGuid)) continue;
                ns.ssid = w.ssid;
                ns.signalPct = w.signalPct;
            }
        }
        out.push_back(std::move(ns));
    }
    std::erase_if(before.adapters, [](const auto& entry) { return !entry.second.seen; });
    std::stable_sort(out.begin(), out.end(), [](const NetStats& a, const NetStats& b) {
        const int ra = listOrder(a.type), rb = listOrder(b.type);
        return ra != rb ? ra < rb : compareI(a.name, b.name) < 0;
    });
    return true;
}

}   // namespace

struct NetCounters::State {
    mutable std::mutex mu;
    std::condition_variable wake, told;
    std::shared_ptr<const std::vector<NetStats>> latest = std::make_shared<const std::vector<NetStats>>();
    std::shared_ptr<const AddressMap> addresses;
    std::shared_ptr<const std::vector<WifiLink>> wifi;
    bool wanted = false, stop = false, running = false, sawWifi = false;
    u64 readings = 0;
};

void NetCounters::threadMain(std::shared_ptr<State> state) {
    State& s = *state;
    SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" network counters");
    setThreadRole(ThreadRole::Background);
    // (Asked here and not by the sampler: the first question loads the library.)
    const bool usable = bindDll(L"iphlpapi.dll");
    Before before;
    for (;;) {
        std::shared_ptr<const AddressMap> addresses;
        std::shared_ptr<const std::vector<WifiLink>> wifi;
        {
            std::unique_lock lk(s.mu);
            s.wake.wait(lk, [&] { return s.wanted || s.stop; });
            if (s.stop) break;
            s.wanted = false;
            addresses = s.addresses;
            wifi = s.wifi;
        }
        heartbeat();
        bool sawWifi = false, read = false;
        std::shared_ptr<const std::vector<NetStats>> fresh;
        try {
            auto list = std::make_shared<std::vector<NetStats>>();
            read = usable && addresses && wifi && readAdapters(before, *addresses, *wifi, *list, sawWifi);
            fresh = std::move(list);
        } catch (const std::bad_alloc&) {
            // No memory for the list: the one before stays.
        }
        std::lock_guard lk(s.mu);
        if (read && fresh) {
            s.latest = std::move(fresh);
            s.sawWifi = sawWifi;
        }
        ++s.readings;   // (also one that failed: whoever waits for the first is not kept waiting for a second)
        s.told.notify_all();
    }
    {
        std::lock_guard lk(s.mu);
        s.running = false;
    }
    s.told.notify_all();
}

NetCounters::NetCounters() : state_(std::make_shared<State>()) {}

NetCounters::~NetCounters() {
    if (!thread_.joinable()) return;
    State& s = *state_;
    bool ended = false;
    {
        std::unique_lock lk(s.mu);
        s.stop = true;
        s.wake.notify_all();
        ended = s.told.wait_for(lk, std::chrono::milliseconds(kStopMs), [&] { return !s.running; });
    }
    if (ended)
        thread_.join();
    else
        thread_.detach();
}

std::shared_ptr<const std::vector<NetStats>> NetCounters::latest() const {
    std::lock_guard lk(state_->mu);
    return state_->latest;
}

bool NetCounters::sawWifiAdapter() const {
    std::lock_guard lk(state_->mu);
    return state_->sawWifi;
}

void NetCounters::request(std::shared_ptr<const AddressMap> addresses,
                          std::shared_ptr<const std::vector<WifiLink>> wifi) {
    State& s = *state_;
    if (!std::exchange(tried_, true)) {
        {
            std::lock_guard lk(s.mu);
            s.running = true;
        }
        try {
            thread_ = std::thread(threadMain, state_);
        } catch (const std::exception&) {
            std::lock_guard lk(s.mu);
            s.running = false;   // Windows cannot give us another thread: there are no adapters
        }
    }
    std::lock_guard lk(s.mu);
    s.addresses = std::move(addresses);
    s.wifi = std::move(wifi);
    s.wanted = true;
    s.wake.notify_one();
}

bool NetCounters::waitForFirst(u32 timeoutMs) {
    State& s = *state_;
    std::unique_lock lk(s.mu);
    s.told.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return s.readings > 0 || !s.running; });
    return s.readings > 0;
}

}   // namespace tw
