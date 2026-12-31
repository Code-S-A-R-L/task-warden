#include "core/netconn_dns.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windns.h>
// clang-format on

#include <deque>

namespace tw {

namespace {

constexpr size_t kMaxEntries = 4096;
constexpr size_t kMaxPeerQueue = 16;   // each can take several seconds, one after the other
constexpr int kMaxWorkers = 2;
constexpr u64 kPositiveTtlMs = 60 * 60 * 1000;   // names are checked again in the background
constexpr u64 kNegativeTtlMs = 5 * 60 * 1000;    // no name, or one that was not confirmed
constexpr u64 kTransientTtlMs = 30 * 1000;       // the look-up failed for a reason other than "no such name"
constexpr u64 kNotifyIntervalMs = 250;
constexpr size_t kMaxHostName = 253;   // characters, as DNS has it
constexpr size_t kMaxLabel = 63;
constexpr int kMaxRecords = 64;   // of one answer

struct AddrHash {
    size_t operator()(const IpAddr& a) const noexcept {
        return std::hash<std::string_view>()(
                   std::string_view(reinterpret_cast<const char*>(a.bytes.data()), a.bytes.size())) ^
               (a.v6 ? 1 : 0);
    }
};

struct Entry {
    std::wstring name;   // empty: not resolved (yet), or there is no name
    bool confirmed = false;
    bool pending = false;   // queued or being resolved
    u64 refreshAt = 0;      // when the next find() queues the address again
    u64 lastUse = 0;        // the last find(), for eviction
};

u64 ttlFor(const DnsCache::Answer& a) {
    if (a.outcome == DnsCache::Outcome::Failed) return kTransientTtlMs;
    return a.outcome == DnsCache::Outcome::Name && a.confirmed ? kPositiveTtlMs : kNegativeTtlMs;
}

// A host name as it may be shown: labels of letters, digits, hyphens and underscores. Anything else in
// an answer (control characters, blanks, look-alike letters) is there to be mistaken for something.
bool isHostName(std::wstring_view name) {
    if (name.empty() || name.size() > kMaxHostName) return false;
    size_t label = 0;
    for (wchar_t c : name) {
        if (c == L'.') {
            if (!label) return false;
            label = 0;
            continue;
        }
        const bool plain =
            (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_';
        if (!plain || ++label > kMaxLabel) return false;
    }
    return label > 0;
}

// Private IPv4 ranges: the only addresses whose name may be known to NetBIOS but not to DNS.
bool isPrivateV4(const IpAddr& a) {
    if (a.v6) return false;
    const auto& b = a.bytes;
    return b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168) ||
           (b[0] == 169 && b[1] == 254);
}

struct RecordsFree {
    void operator()(DNS_RECORDW* r) const { DnsRecordListFree(r, DnsFreeRecordList); }
};
using Records = std::unique_ptr<DNS_RECORDW, RecordsFree>;

DNS_STATUS query(const wchar_t* name, WORD type, DWORD options, Records& out) {
    PDNS_RECORD records = nullptr;
    const DNS_STATUS st = DnsQuery_W(name, type, options, nullptr, &records, nullptr);
    out.reset(records);
    return st;
}

// ---------------------------------------------------------------- asking Windows
class SystemResolver {
public:
    // `peersMaySee`: the computers on the local network may be asked as well, all at once (Options::askPeers).
    // Otherwise only name servers are: the computer that has the address would be the one to answer a question
    // put to everybody, and so would learn that somebody is looking.
    explicit SystemResolver(bool peersMaySee)
        : privacy_(peersMaySee ? 0 : DNS_QUERY_NO_MULTICAST | DNS_QUERY_NO_NETBT) {}
    ~SystemResolver() {
        if (winsock_) WSACleanup();
    }
    SystemResolver(const SystemResolver&) = delete;
    SystemResolver& operator=(const SystemResolver&) = delete;

    DnsCache::Answer ask(const IpAddr& address, bool askPeer) {
        return askPeer ? askComputer(address) : askNameService(address);
    }

private:
    using Answer = DnsCache::Answer;
    using Outcome = DnsCache::Outcome;

    // PTR query through the DNS client: its cache, the hosts file, DNS and, where peers may see it, mDNS and
    // LLMNR for on-link addresses. Answers in tens of milliseconds where GetNameInfoW takes seconds (see below).
    Answer askNameService(const IpAddr& address) const {
        if (!haveDll(L"dnsapi.dll")) return {Outcome::NoName};   // no DNS client library: addresses stay as numbers
        const auto& b = address.bytes;
        wchar_t question[80];
        if (address.v6) {
            wchar_t* p = question;
            for (size_t i = 16; i-- > 0;)
                p += swprintf_s(p, 5, L"%x.%x.", b[i] & 15, b[i] >> 4);
            wcscpy_s(p, 9, L"ip6.arpa");
        } else {
            swprintf_s(question, L"%u.%u.%u.%u.in-addr.arpa", b[3], b[2], b[1], b[0]);
        }
        Records records;
        const DNS_STATUS st = query(question, DNS_TYPE_PTR, DNS_QUERY_STANDARD | privacy_, records);
        if (st == DNS_ERROR_RCODE_NAME_ERROR || st == DNS_INFO_NO_RECORDS) return {Outcome::NoName};
        if (st != ERROR_SUCCESS) return {Outcome::Failed};
        int seen = 0;
        for (const DNS_RECORDW* r = records.get(); r && seen < kMaxRecords; r = r->pNext, ++seen) {
            if (r->wType != DNS_TYPE_PTR || r->Flags.S.Section != DnsSectionAnswer || !r->Data.PTR.pNameHost) continue;
            Answer a{Outcome::Name};
            a.name.assign(r->Data.PTR.pNameHost, wcsnlen(r->Data.PTR.pNameHost, kMaxHostName + 2));
            if (!a.name.empty() && a.name.back() == L'.') a.name.pop_back();
            if (!isHostName(a.name)) continue;
            a.confirmed = leadsTo(a.name, address);
            return a;
        }
        return {Outcome::NoName};
    }

    // Does the name, looked up in turn, have this address?
    bool leadsTo(const std::wstring& name, const IpAddr& address) const {
        // A full name is asked for as it is; without this, the computer's own domain is tried behind it as well.
        const DWORD options =
            privacy_ | (name.find(L'.') != std::wstring::npos ? DNS_QUERY_TREAT_AS_FQDN : DNS_QUERY_STANDARD);
        const WORD type = address.v6 ? DNS_TYPE_AAAA : DNS_TYPE_A;
        Records records;
        if (query(name.c_str(), type, options, records) != ERROR_SUCCESS) return false;
        int seen = 0;
        for (const DNS_RECORDW* r = records.get(); r && seen < kMaxRecords; r = r->pNext, ++seen) {
            if (r->wType != type) continue;
            const void* found = address.v6 ? static_cast<const void*>(&r->Data.AAAA.Ip6Address) : &r->Data.A.IpAddress;
            if (memcmp(found, address.bytes.data(), address.v6 ? 16 : 4) == 0) return true;
        }
        return false;
    }

    // Full Winsock reverse look-up, which adds NetBIOS: a question to the computer at that address. It
    // waits for the NetBIOS timeouts (about 4.5 s) even when DNS has already answered. The answer is what that
    // computer says of itself, so it is never a confirmed name.
    Answer askComputer(const IpAddr& address) {
        std::call_once(winsockOnce_, [this] {
            WSADATA data;
            winsock_ = haveDll(L"ws2_32.dll") && WSAStartup(MAKEWORD(2, 2), &data) == 0;
        });
        if (!winsock_ || address.v6) return {Outcome::NoName};
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        memcpy(&sa.sin_addr, address.bytes.data(), 4);
        wchar_t host[NI_MAXHOST] = L"";
        const int rc =
            GetNameInfoW(reinterpret_cast<const SOCKADDR*>(&sa), sizeof(sa), host, NI_MAXHOST, nullptr, 0, NI_NAMEREQD);
        if (rc == 0 && host[0]) return {Outcome::Name, std::wstring(host, wcsnlen(host, _countof(host)))};
        return {rc == WSAHOST_NOT_FOUND || rc == WSANO_DATA ? Outcome::NoName : Outcome::Failed};
    }

    const DWORD privacy_;   // DNS_QUERY_... flags for every question to the name service
    std::once_flag winsockOnce_;
    bool winsock_ = false;
};

}   // namespace

// Shared with the resolver callbacks, which may outlive the DnsCache: a look-up cannot be cancelled, so
// the destructor abandons the ones in flight instead of waiting for them. An abandoned callback only
// touches this block, which it keeps alive.
struct DnsCache::State {
    // Set once, before any other thread knows of this block.
    Resolver resolver;
    std::function<u64()> clock;
    std::function<void(std::function<void()>)> post;
    bool askPeers = false;

    std::mutex mu;   // for everything below
    std::unordered_map<IpAddr, Entry, AddrHash> cache;
    // Addresses waiting for the name service, and those it had no name for, waiting for the slow second
    // try. An address is in one of them only while its cache entry is pending, so kMaxEntries bounds both.
    std::deque<IpAddr> queue, peerQueue;
    bool peerActive = false;   // at most one worker sits in the slow look-up, the other stays responsive
    int workers = 0;           // resolver callbacks submitted and not yet finished
    int busy = 0;              // of those, how many are inside a look-up right now
    // set by ~DnsCache: from then on the timer is not touched and nobody is told anything
    bool stop = false;
    std::shared_ptr<const std::function<void()>> onResolved;
    PTP_TIMER timer = nullptr;   // makes one notification of many
    bool timerArmed = false;
    u64 lastNotify = 0;

    // All *Locked functions require mu to be held.
    bool hasWorkLocked() const { return !queue.empty() || (!peerQueue.empty() && !peerActive); }

    static void submitLocked(const std::shared_ptr<State>& self) {
        State& s = *self;
        // Only add a worker when there is more work than workers already on their way to it.
        const size_t work = s.queue.size() + ((!s.peerQueue.empty() && !s.peerActive) ? 1 : 0);
        if (s.stop || s.workers >= kMaxWorkers || work <= static_cast<size_t>(s.workers - s.busy)) return;
        auto* ctx = new (std::nothrow) std::shared_ptr<State>(self);
        if (!ctx) return;
        if (TrySubmitThreadpoolCallback(&State::resolveCallback, ctx, nullptr))
            ++s.workers;
        else
            delete ctx;   // stays queued; the next find() tries again
    }

    // Drops the least recently used quarter of the settled entries.
    bool evictLocked() {
        std::vector<std::pair<u64, IpAddr>> settled;
        settled.reserve(cache.size());
        for (const auto& [key, e] : cache)
            if (!e.pending) settled.emplace_back(e.lastUse, key);
        if (settled.empty()) return false;
        const size_t n = std::min(settled.size(), kMaxEntries / 4);
        std::nth_element(settled.begin(), settled.begin() + static_cast<ptrdiff_t>(n - 1), settled.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < n; ++i)
            cache.erase(settled[i].second);
        return true;
    }

    void notifyLocked() {
        if (timerArmed || !timer) return;
        timerArmed = true;
        const u64 now = clock();
        const u64 due = lastNotify + kNotifyIntervalMs;
        // relative, 100ns
        const LONGLONG delay = now >= due ? 0 : -static_cast<LONGLONG>(std::min(due - now, kNotifyIntervalMs)) * 10000;
        FILETIME ft{static_cast<DWORD>(delay), static_cast<DWORD>(delay >> 32)};
        SetThreadpoolTimer(timer, &ft, 0, 0);
    }

    // What a look-up came back with, for an entry that waited for it.
    void settleLocked(Entry& e, Answer answer) {
        // Nothing is taken from an answer but a host name, whoever the resolver is.
        if (answer.outcome == Outcome::Name && !isHostName(answer.name)) answer = Answer{Outcome::NoName};
        e.pending = false;
        e.refreshAt = clock() + ttlFor(answer);
        if (answer.outcome == Outcome::Failed) return;   // keep a name we already had
        if (e.name == answer.name && e.confirmed == answer.confirmed) return;
        e.name = std::move(answer.name);
        e.confirmed = answer.confirmed;
        notifyLocked();
    }

    static void CALLBACK resolveCallback(PTP_CALLBACK_INSTANCE instance, PVOID context) {
        std::unique_ptr<std::shared_ptr<State>> hold(static_cast<std::shared_ptr<State>*>(context));
        State& s = **hold;
        CallbackMayRunLong(instance);

        std::unique_lock lk(s.mu);
        while (!s.stop && s.hasWorkLocked()) {
            const bool peer = s.queue.empty();
            std::deque<IpAddr>& from = peer ? s.peerQueue : s.queue;
            const IpAddr key = from.front();
            from.pop_front();
            if (peer) s.peerActive = true;
            ++s.busy;
            lk.unlock();

            Answer answer;
            try {
                answer = s.resolver(key, peer);
            } catch (const std::bad_alloc&) {
                answer = Answer{};   // no memory for it now: asked again soon
            }

            lk.lock();
            --s.busy;
            if (peer) s.peerActive = false;
            if (s.stop) break;
            auto it = s.cache.find(key);
            if (it == s.cache.end()) continue;
            if (!peer && s.askPeers && answer.outcome != Outcome::Name && isPrivateV4(key) &&
                s.peerQueue.size() < kMaxPeerQueue) {
                try {
                    s.peerQueue.push_back(key);   // still pending
                    continue;
                } catch (const std::bad_alloc&) {
                    // No room to wait in: settled as it is.
                }
            }
            s.settleLocked(it->second, std::move(answer));
        }
        --s.workers;
    }

    static void CALLBACK notifyCallback(PTP_CALLBACK_INSTANCE, PVOID context, PTP_TIMER) {
        State& s = *static_cast<State*>(context);   // ~DnsCache waits for this callback before it lets go of the block
        std::shared_ptr<const std::function<void()>> fn;
        {
            std::lock_guard lk(s.mu);
            s.timerArmed = false;
            s.lastNotify = s.clock();
            if (!s.stop) fn = s.onResolved;
        }
        if (!fn || !*fn) return;
        try {
            if (s.post)
                s.post([fn] { (*fn)(); });
            else
                (*fn)();
        } catch (const std::bad_alloc&) {
            // No memory to tell anyone: the names are in the cache and show at the next refresh.
        }
    }
};

DnsCache::DnsCache() : DnsCache(Options{}) {}

DnsCache::DnsCache(Options options) : state_(std::make_shared<State>()) {
    State& s = *state_;
    s.resolver = std::move(options.resolver);
    if (!s.resolver)
        s.resolver = [windows = std::make_shared<SystemResolver>(options.askPeers)](const IpAddr& address,
                                                                                    bool askPeer) {
            return windows->ask(address, askPeer);
        };
    s.clock = std::move(options.clock);
    if (!s.clock)
        s.clock = [] {
            return static_cast<u64>(GetTickCount64());
        };
    s.post = std::move(options.post);
    s.askPeers = options.askPeers;
    s.onResolved = std::make_shared<const std::function<void()>>(std::move(options.onResolved));
    // Without a timer nobody is told of new names: they show at the next refresh.
    if (const PTP_TIMER timer = CreateThreadpoolTimer(&State::notifyCallback, state_.get(), nullptr)) s.timer = timer;
}

DnsCache::~DnsCache() {
    State& s = *state_;
    {
        std::lock_guard lk(s.mu);
        s.stop = true;
        s.queue.clear();
        s.peerQueue.clear();
    }
    if (s.timer) {
        SetThreadpoolTimer(s.timer, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(s.timer, TRUE);
        CloseThreadpoolTimer(s.timer);
        s.timer = nullptr;
    }
}

DnsCache::Handler& DnsCache::Handler::operator=(std::function<void()> fn) {
    auto next = std::make_shared<const std::function<void()>>(std::move(fn));
    State& s = *owner_.state_;
    std::lock_guard lk(s.mu);
    s.onResolved.swap(next);
    return *this;
}

DnsCache::Host DnsCache::find(const IpAddr& address) {
    if (address.unspecified()) return {};   // 0.0.0.0 and :: are nobody
    try {
        State& s = *state_;
        const u64 now = s.clock();
        std::lock_guard lk(s.mu);
        auto it = s.cache.find(address);
        if (it == s.cache.end()) {
            if (s.cache.size() >= kMaxEntries && !s.evictLocked()) return {};
            it = s.cache.emplace(address, Entry{}).first;
        }
        Entry& e = it->second;
        e.lastUse = now;
        if (!e.pending && now >= e.refreshAt) {
            s.queue.push_back(address);
            e.pending = true;
        }
        State::submitLocked(state_);
        return {e.name, e.confirmed};
    } catch (const std::bad_alloc&) {
        return {};   // out of memory: the address stays a number
    }
}

std::wstring DnsCache::lookup(std::span<const u8, 16> address, bool v6) {
    Host host = find(IpAddr::from(address, v6));
    if (!host.name.empty() && !host.confirmed) host.name += L" (unconfirmed)";
    return std::move(host.name);
}

}   // namespace tw
