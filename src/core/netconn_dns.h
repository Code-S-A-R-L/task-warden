// Names for remote addresses: an asynchronous cache of reverse look-ups.
//
// A look-up is not a private matter: the question goes to the name server of whoever owns the
// address, and the answer is whatever that owner chose to publish. So a name is looked up in turn, and
// shown as unconfirmed unless it leads back to the address; what is not a plain host name is not shown
// at all; and the computers behind the addresses are never asked themselves unless the owner of the
// cache says so (Options::askPeers).
#pragma once

#include "core/netconn_addr.h"

namespace tw {

class DnsCache {
public:
    enum class Outcome : u8 { Name, NoName, Failed };   // Failed: for the moment only, worth asking again soon
    struct Answer {
        Outcome outcome = Outcome::Failed;
        std::wstring name;
        bool confirmed = false;   // the name, looked up in turn, leads back to the address
    };
    // Looks up one address. Runs on a background thread and may take seconds. `askPeer` false: ask the
    // name service. True (only with Options::askPeers): the second try, which asks the computer itself.
    using Resolver = std::function<Answer(const IpAddr& address, bool askPeer)>;

    struct Options {
        // Called when new names have arrived, at most a few times a second.
        std::function<void()> onResolved;
        // Hands a call to the thread that is to make it. With it, `onResolved` runs wherever `post` takes
        // it, possibly after the cache has gone: it must hold on to what it uses. Without it,
        // `onResolved` runs on a background thread and must not wait for the thread that owns the cache.
        std::function<void(std::function<void()>)> post;
        // Ask the computers on the local network as well: all of them for an address that is on it (mDNS,
        // LLMNR), and the computer itself for a private IPv4 address without a name in DNS (NetBIOS). It
        // sees the question, and one that does not answer takes several seconds. False: name servers only.
        bool askPeers = false;
        Resolver resolver;            // null: ask Windows
        std::function<u64()> clock;   // milliseconds; null: GetTickCount64
    };

    DnsCache();
    explicit DnsCache(Options options);
    // Never waits for a look-up: the ones in flight are abandoned and finish on their own.
    ~DnsCache();
    DnsCache(const DnsCache&) = delete;
    DnsCache& operator=(const DnsCache&) = delete;

    struct Host {
        std::wstring name;   // empty: not known (yet)
        bool confirmed = false;
    };
    // The name of an address as far as it is known. Never waits: an address that is new, or whose
    // answer has grown old, is queued for a background look-up.
    Host find(const IpAddr& address);
    // The same as text to show: "dns.google", "host.example (unconfirmed)", or empty.
    std::wstring lookup(std::span<const u8, 16> address, bool v6);

    // Replaces Options::onResolved. May be assigned at any time and from any thread.
    class Handler {
    public:
        Handler& operator=(std::function<void()> fn);

    private:
        friend class DnsCache;
        explicit Handler(DnsCache& owner) : owner_(owner) {}
        DnsCache& owner_;
    };
    Handler onResolved{*this};

private:
    struct State;
    std::shared_ptr<State> state_;
};

}   // namespace tw
