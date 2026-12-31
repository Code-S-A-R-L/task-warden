// Tests for core/netconn: the table of TCP and UDP endpoints, closing a connection, and the cache of
// host names. The table is checked against sockets this program opens on the loopback address, the
// names against a resolver made here: nothing leaves the computer.
//
// Left out by default: a comparison of the whole table with netstat, and real look-ups.
#include "harness.h"

#include "core/netconn.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <set>

using namespace tests;

namespace {

constexpr u32 kEstablished = 5;   // MIB_TCP_STATE_ESTAB

// ---------------------------------------------------------------- names and addresses
void testNames() {
    for (u32 s = 1; s <= 12; ++s)
        expect(tcpStateName(s)[0] != 0, format(L"TCP state %u has a name", s));
    CHECK(tcpStateName(0)[0] == 0 && tcpStateName(13)[0] == 0 && tcpStateName(0xFFFFFFFF)[0] == 0);
    CHECK(std::wstring(tcpStateName(Connection::kListen)) == L"Listen" &&
          std::wstring(tcpStateName(kEstablished)) == L"Established" && std::wstring(tcpStateName(11)) == L"Time wait");
    CHECK(std::wstring(protoName(Connection::TCP4)) == L"TCP" && std::wstring(protoName(Connection::TCP6)) == L"TCPv6");
    CHECK(std::wstring(protoName(Connection::UDP4)) == L"UDP" && std::wstring(protoName(Connection::UDP6)) == L"UDPv6");

    const struct {
        u16 port;
        bool tcp;
        const wchar_t* name;
    } ports[] = {
        {21, true, L"ftp"},
        {22, true, L"ssh"},
        {23, true, L"telnet"},
        {25, true, L"smtp"},
        {53, true, L"dns"},
        {53, false, L"dns"},
        {67, false, L"dhcp-server"},
        {67, true, L""},
        {68, false, L"dhcp-client"},
        {80, true, L"http"},
        {88, true, L"kerberos"},
        {110, true, L"pop3"},
        {123, false, L"ntp"},
        {123, true, L""},
        {135, true, L"epmap"},
        {137, false, L"netbios-ns"},
        {138, false, L"netbios-dgm"},
        {139, true, L"netbios-ssn"},
        {143, true, L"imap"},
        {161, false, L"snmp"},
        {389, true, L"ldap"},
        {443, true, L"https"},
        {443, false, L"https"},
        {445, true, L"microsoft-ds"},
        {465, true, L"smtps"},
        {636, true, L"ldaps"},
        {993, true, L"imaps"},
        {995, true, L"pop3s"},
        {1433, true, L"ms-sql"},
        {1900, false, L"ssdp"},
        {3306, true, L"mysql"},
        {3389, true, L"rdp"},
        {3702, false, L"wsd"},
        {5353, false, L"mdns"},
        {5353, true, L""},
        {5355, false, L"llmnr"},
        {5432, true, L"postgres"},
        {6379, true, L"redis"},
        {8080, true, L"http-alt"},
        {8443, true, L"https-alt"},
        {0, true, L""},
        {1, true, L""},
        {49152, true, L""},
        {65535, false, L""},
    };
    for (const auto& p : ports) {
        const std::wstring got = portServiceName(p.port, p.tcp);
        expect(
            got == p.name,
            format(L"port %u/%s is %s", p.port, p.tcp ? L"tcp" : L"udp", *p.name ? p.name : L"nothing in particular"),
            got);
    }
}

Connection sampleV6() {
    Connection d;
    d.proto = Connection::TCP6;
    d.state = kEstablished;
    d.localAddr[0] = 0xfe;
    d.localAddr[1] = 0x80;
    d.localAddr[15] = 1;
    d.localScope = 12;
    d.remoteAddr[0] = 0x20;
    d.remoteAddr[1] = 0x01;
    d.remoteAddr[2] = 0x0d;
    d.remoteAddr[3] = 0xb8;
    d.remoteAddr[15] = 1;
    return d;
}

void testAddresses() {
    Connection c;
    c.proto = Connection::TCP4;
    c.state = kEstablished;
    const u8 local[4] = {192, 168, 1, 5}, remote[4] = {8, 8, 8, 8};
    memcpy(c.localAddr, local, 4);
    memcpy(c.remoteAddr, remote, 4);
    CHECK(connLocalAddress(c) == L"192.168.1.5" && connRemoteAddress(c) == L"8.8.8.8");
    c.state = Connection::kListen;
    CHECK(connRemoteAddress(c).empty());   // a listener has no other end
    c.proto = Connection::UDP4;
    c.state = 0;
    CHECK(connRemoteAddress(c).empty());

    CHECK(connLocalAddress(sampleV6()) == L"[fe80::1%12]" && connRemoteAddress(sampleV6()) == L"[2001:db8::1]");
    Connection any;
    any.proto = Connection::UDP6;
    CHECK(connLocalAddress(any) == L"[::]" && connRemoteAddress(any).empty());
}

// What makes two rows the same endpoint: everything but the state.
void testIdentity() {
    const Connection d = sampleV6();
    Connection same = d;
    same.state = 11;
    CHECK(same == d && same.key() == d.key());
    const struct {
        const wchar_t* what;
        void (*change)(Connection&);
    } changes[] = {
        {L"process",
         [](Connection& k) {
             k.pid = 7;
         }},
        {L"local port",
         [](Connection& k) {
             k.localPort = 1;
         }},
        {L"remote port",
         [](Connection& k) {
             k.remotePort = 1;
         }},
        {L"local address",
         [](Connection& k) {
             k.localAddr[7] = 9;
         }},
        {L"remote address",
         [](Connection& k) {
             k.remoteAddr[7] = 9;
         }},
        {L"local scope",
         [](Connection& k) {
             k.localScope = 13;
         }},
        {L"remote scope",
         [](Connection& k) {
             k.remoteScope = 1;
         }},
        {L"protocol",
         [](Connection& k) {
             k.proto = Connection::UDP6;
         }},
        {L"creation time",
         [](Connection& k) {
             k.createTime = 1;
         }},
    };
    for (const auto& c : changes) {
        Connection k = d;
        c.change(k);
        expect(!(k == d) && k.key() != d.key(), std::wstring(L"another ") + c.what + L" is another endpoint");
    }
}

// ---------------------------------------------------------------- sockets of our own
class Winsock {
public:
    Winsock() {
        WSADATA data;
        if (const int rc = WSAStartup(MAKEWORD(2, 2), &data))
            abandon(L"no Winsock: " + errorMessage(static_cast<DWORD>(rc)));
    }
    ~Winsock() { WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Socket {
public:
    explicit Socket(SOCKET s = INVALID_SOCKET) : s_(s) {}
    Socket(Socket&& o) noexcept : s_(o.s_) { o.s_ = INVALID_SOCKET; }
    Socket& operator=(Socket&& o) noexcept {
        if (this != &o) {
            close();
            s_ = o.s_;
            o.s_ = INVALID_SOCKET;
        }
        return *this;
    }
    ~Socket() { close(); }
    void close() {
        if (s_ != INVALID_SOCKET) closesocket(s_);
        s_ = INVALID_SOCKET;
    }
    SOCKET get() const { return s_; }
    explicit operator bool() const { return s_ != INVALID_SOCKET; }

private:
    SOCKET s_;
};

struct Address {
    sockaddr_storage storage{};
    int length = 0;
    const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&storage); }
};
Address loopback(int family, u16 port) {
    Address a;
    if (family == AF_INET) {
        auto* in = reinterpret_cast<sockaddr_in*>(&a.storage);
        in->sin_family = AF_INET;
        in->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        in->sin_port = htons(port);
        a.length = sizeof(*in);
    } else {
        auto* in = reinterpret_cast<sockaddr_in6*>(&a.storage);
        in->sin6_family = AF_INET6;
        in->sin6_addr.u.Byte[15] = 1;   // ::1
        in->sin6_port = htons(port);
        a.length = sizeof(*in);
    }
    return a;
}
u16 boundPort(const Socket& s) {
    sockaddr_storage ss{};
    int length = sizeof(ss);
    if (getsockname(s.get(), reinterpret_cast<sockaddr*>(&ss), &length)) return 0;
    return ntohs(ss.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port
                                          : reinterpret_cast<sockaddr_in*>(&ss)->sin_port);
}

// A listener, a connection to it with both of its ends, and a UDP socket - all in this process.
struct Sockets {
    Socket listener, client, accepted, udp;
    u16 listenPort = 0, clientPort = 0, udpPort = 0;
    std::wstring why;   // what did not work; empty: complete

    explicit Sockets(int family) { open(family); }
    bool complete() const { return why.empty(); }
    void close() {
        for (Socket* s : {&client, &accepted, &listener, &udp})
            s->close();
    }
    // Whether what is sent at one end still arrives at the other.
    bool alive() const {
        const DWORD timeout = 5000;
        setsockopt(accepted.get(), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        char in = 0;
        return send(client.get(), "x", 1, 0) == 1 && recv(accepted.get(), &in, 1, 0) == 1 && in == 'x';
    }

private:
    void open(int family) {
        const auto fail = [&](const wchar_t* step) {
            why = std::wstring(step) + L": " + errorMessage(static_cast<DWORD>(WSAGetLastError()));
        };
        Address any = loopback(family, 0);
        listener = Socket(socket(family, SOCK_STREAM, IPPROTO_TCP));
        if (!listener || bind(listener.get(), any.get(), any.length) || listen(listener.get(), 1))
            return fail(L"listening");
        listenPort = boundPort(listener);
        client = Socket(socket(family, SOCK_STREAM, IPPROTO_TCP));
        const Address target = loopback(family, listenPort);
        if (!client || connect(client.get(), target.get(), target.length)) return fail(L"connecting");
        clientPort = boundPort(client);
        accepted = Socket(accept(listener.get(), nullptr, nullptr));
        if (!accepted) return fail(L"accepting");
        udp = Socket(socket(family, SOCK_DGRAM, IPPROTO_UDP));
        if (!udp || bind(udp.get(), any.get(), any.length)) return fail(L"a UDP socket");
        udpPort = boundPort(udp);
    }
};

struct Endpoint {
    const wchar_t* what;
    Connection::Proto proto;
    const wchar_t* local;
    u16 localPort;
    const wchar_t* remote;
    u16 remotePort;
    u32 state;
};
std::vector<Endpoint> endpointsOf(const Sockets& s, bool v6) {
    const wchar_t* address = v6 ? L"[::1]" : L"127.0.0.1";
    const auto tcp = v6 ? Connection::TCP6 : Connection::TCP4, udp = v6 ? Connection::UDP6 : Connection::UDP4;
    return {{L"the listener", tcp, address, s.listenPort, L"", 0, Connection::kListen},
            {L"the connecting end", tcp, address, s.clientPort, address, s.listenPort, kEstablished},
            {L"the accepting end", tcp, address, s.listenPort, address, s.clientPort, kEstablished},
            {L"the UDP socket", udp, address, s.udpPort, L"", 0, 0}};
}
std::optional<Connection> findOurs(const std::vector<Connection>& rows, const Endpoint& e) {
    for (const auto& c : rows)
        if (c.proto == e.proto && c.pid == GetCurrentProcessId() && c.localPort == e.localPort &&
            c.remotePort == e.remotePort && connLocalAddress(c) == e.local && connRemoteAddress(c) == e.remote)
            return c;
    return std::nullopt;
}

void checkOwnSockets(int family) {
    const bool v6 = family == AF_INET6;
    const wchar_t* kind = v6 ? L"IPv6" : L"IPv4";
    const u64 started = nowFileTime();
    Sockets mine(family);
    if (!mine.complete()) {
        if (v6) return skip(L"IPv6 sockets in the table", mine.why);   // (a computer can do without)
        abandon(L"no sockets on the loopback address: " + mine.why);
    }
    u32 error = 99;
    const auto rows = enumConnections(&error);
    const u64 ended = nowFileTime();
    CHECK(error == 0);
    const auto endpoints = endpointsOf(mine, v6);
    std::vector<Connection> found;
    constexpr u64 kSecond = 10'000'000;   // the stamps come from a clock that ticks more slowly than the one read here
    for (const auto& e : endpoints) {
        const auto c = findOurs(rows, e);
        const std::wstring what = std::wstring(kind) + L": " + e.what + L" is listed, with this process as its owner";
        if (!expect(c.has_value(), what)) continue;
        expect(c->state == e.state, what + L" and its state", tcpStateName(c->state));
        expect(c->createTime + kSecond >= started && c->createTime <= ended + kSecond,
               what + L" and the time it was made", fmtFileTime(c->createTime, true, true));
        CHECK(c->isListening() == (e.state == Connection::kListen));
        found.push_back(*c);
    }
    // The same sockets, read again, are the same rows; different ones are different.
    const auto again = enumConnections();
    std::set<u64> keys;
    size_t kept = 0;
    for (const auto& c : found) {
        keys.insert(c.key());
        kept += std::count(again.begin(), again.end(), c) == 1;
    }
    expect(keys.size() == found.size() && kept == found.size(),
           std::wstring(kind) + L": rows keep their identity from one reading to the next",
           format(L"%zu of %zu", kept, found.size()));

    mine.close();
    const bool gone = eventually([&] {
        const auto now = enumConnections();
        return !findOurs(now, endpoints[0]) && !findOurs(now, endpoints[3]);
    });
    expect(gone, std::wstring(kind) + L": closed sockets leave the table");
}

void testOwnSockets() {
    const Winsock winsock;
    checkOwnSockets(AF_INET);
    checkOwnSockets(AF_INET6);
}

// Two sockets of one process on the same address and port: only their age tells them apart.
void testSharedPort() {
    const Winsock winsock;
    const BOOL yes = TRUE;
    Socket first(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)), second(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    for (const Socket* s : {&first, &second})
        setsockopt(s->get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    const Address any = loopback(AF_INET, 0);
    if (!first || !second || bind(first.get(), any.get(), any.length)) abandon(L"no UDP socket");
    const u16 port = boundPort(first);
    Sleep(100);   // the clock behind the creation times ticks about every 16 ms
    const Address same = loopback(AF_INET, port);
    if (bind(second.get(), same.get(), same.length))
        return skip(L"two sockets on one port", errorMessage(static_cast<DWORD>(WSAGetLastError())));
    std::vector<Connection> rows;
    for (const auto& c : enumConnections())
        if (c.proto == Connection::UDP4 && c.pid == GetCurrentProcessId() && c.localPort == port) rows.push_back(c);
    if (CHECK(rows.size() == 2)) CHECK(!(rows[0] == rows[1]) && rows[0].key() != rows[1].key());
}

// Things that hold for every row there is, whoever it belongs to.
void testWholeTable() {
    ConnectionReader reader;
    std::vector<Connection> rows;
    const u32 error = reader.read(rows);
    expect(error == 0, L"the tables can be read", errorMessage(error));
    std::map<Connection::Proto, size_t> counts;
    size_t wrongState = 0, wrongRemote = 0, collisions = 0;
    std::unordered_map<u64, const Connection*> byKey;
    for (const auto& c : rows) {
        ++counts[c.proto];
        wrongState += c.isTcp() == (c.state == 0);   // TCP has a state, UDP has none
        const u8 none[16] = {};
        if (!c.isTcp() || c.isListening()) wrongRemote += c.remotePort != 0 || memcmp(c.remoteAddr, none, 16) != 0;
        // One key for two rows that are not the same endpoint would make a list mistake one for the other.
        const auto [it, added] = byKey.emplace(c.key(), &c);
        if (!added) collisions += !(*it->second == c);
    }
    note(L"%zu rows: TCP %zu, TCPv6 %zu, UDP %zu, UDPv6 %zu", rows.size(), counts[Connection::TCP4],
         counts[Connection::TCP6], counts[Connection::UDP4], counts[Connection::UDP6]);
    CHECK(wrongState == 0 && wrongRemote == 0 && collisions == 0);
    int failed = 0;
    checkNoHandleLeft(L"reading the tables", 300, [&] { failed += reader.read(rows) != 0; });
    CHECK(failed == 0);
}

// ---------------------------------------------------------------- closing a connection
void testClosing() {
    const Winsock winsock;
    Sockets v4(AF_INET);
    if (!v4.complete()) abandon(L"no sockets on the loopback address: " + v4.why);
    const auto rows = enumConnections();
    const auto endpoints = endpointsOf(v4, false);
    const auto listener = findOurs(rows, endpoints[0]), client = findOurs(rows, endpoints[1]),
               udp = findOurs(rows, endpoints[3]);
    if (!CHECK(listener && client && udp)) return;

    CHECK(!canCloseConnection(*udp) && !canCloseConnection(*listener) && canCloseConnection(*client));
    CHECK(!canCloseConnection(sampleV6()));
    for (const Connection& c : {*udp, *listener, sampleV6()}) {
        const CloseOutcome r = closeConnection(c);
        expect(r.result == CloseResult::NotPossible && !r.message.empty(),
               std::wstring(L"what cannot be closed is refused: ") + protoName(c.proto), r.message);
    }

    // A row that is out of date: the same addresses, but not the connection that has them now.
    Connection other = *client;
    other.createTime -= 1;
    const CloseOutcome stale = closeConnection(other);
    expect(stale.result == CloseResult::Gone && !stale.message.empty(),
           L"a connection that is not the listed one is left alone", stale.message);
    CHECK(v4.alive());

    // The connection itself: only an administrator can. Whatever the answer is, it has to be true.
    const CloseOutcome r = closeConnection(*client);
    const bool alive = v4.alive();
    expect((r.result == CloseResult::Closed) == !alive && r.message.empty() == !alive,
           L"the answer says whether the connection was closed",
           (alive ? L"it lives: " : L"it is closed: ") + r.message);
    if (!isElevated())
        expect(r.result == CloseResult::NeedsAdmin && !r.message.empty() && alive,
               L"without administrator rights it is refused, and the connection lives", r.message);
}

// ---------------------------------------------------------------- the cache of host names
IpAddr v4(u8 a, u8 b, u8 c, u8 d) {
    const u8 field[16] = {a, b, c, d};
    return IpAddr::from(field, false);
}
IpAddr v6(const char* text) {
    u8 field[16] = {};
    if (inet_pton(AF_INET6, text, field) != 1) abandon(L"not an IPv6 address");
    return IpAddr::from(field, true);
}

// Answers in place of the name service, when it is told to. Look-ups can outlive the cache that asked
// for them, so everything they use is shared.
struct FakeService {
    struct Question {
        IpAddr address;
        bool askPeer = false;
    };
    std::mutex mu;
    std::vector<Question> asked;
    std::map<std::wstring, DnsCache::Answer> answers;   // by address; any other: no name
    int inside = 0, mostInside = 0;
    std::atomic<u64> clock{1'000'000};                         // milliseconds; moves when a test moves it
    Handle open{CreateEventW(nullptr, TRUE, TRUE, nullptr)};   // while it is not set, look-ups hang

    size_t askedCount() {
        std::lock_guard lk(mu);
        return asked.size();
    }
    size_t askedCount(const IpAddr& address) {
        std::lock_guard lk(mu);
        return static_cast<size_t>(
            std::count_if(asked.begin(), asked.end(), [&](const Question& q) { return q.address == address; }));
    }
    void answer(const IpAddr& address, DnsCache::Outcome outcome, const wchar_t* name = L"", bool confirmed = true) {
        std::lock_guard lk(mu);
        answers[ipText(address)] = DnsCache::Answer{outcome, name, confirmed};
    }
    // Every answer has been given, and the cache has had time to take it in.
    bool settled(size_t questions) {
        const bool given = eventually([&] {
            std::lock_guard lk(mu);
            return asked.size() >= questions && inside == 0;
        });
        Sleep(100);
        return given;
    }
};

DnsCache::Options optionsFor(const std::shared_ptr<FakeService>& service) {
    DnsCache::Options o;
    o.clock = [service] {
        return service->clock.load();
    };
    o.resolver = [service](const IpAddr& address, bool askPeer) {
        {
            std::lock_guard lk(service->mu);
            service->asked.push_back({address, askPeer});
            service->mostInside = std::max(service->mostInside, ++service->inside);
        }
        WaitForSingleObject(service->open.get(), 60000);
        std::lock_guard lk(service->mu);
        --service->inside;
        const auto it = service->answers.find(ipText(address));
        return it == service->answers.end() ? DnsCache::Answer{DnsCache::Outcome::NoName, {}, false} : it->second;
    };
    return o;
}

constexpr u64 kMinute = 60'000, kDay = 24 * 60 * kMinute;

void testNameCache() {
    const auto service = std::make_shared<FakeService>();
    const IpAddr named = v4(192, 0, 2, 1), nameless = v4(192, 0, 2, 2), failing = v4(192, 0, 2, 3),
                 six = v6("2001:db8::5");
    service->answer(named, DnsCache::Outcome::Name, L"host.example");
    service->answer(failing, DnsCache::Outcome::Failed);
    service->answer(six, DnsCache::Outcome::Name, L"six.example", false);
    std::atomic<int> told{0};
    std::atomic<DWORD> toldOn{0};
    DnsCache::Options options = optionsFor(service);
    options.onResolved = [&] {
        toldOn = GetCurrentThreadId();
        ++told;
    };
    DnsCache cache(std::move(options));

    CHECK(cache.find(IpAddr{}).name.empty() && cache.find(v6("::")).name.empty());   // nobody's address

    // While the service does not answer, asking again and again neither waits nor asks twice.
    ResetEvent(service->open.get());
    int early = 0;
    for (int i = 0; i < 1000; ++i)
        for (const IpAddr& a : {named, nameless, failing, six})
            early += !cache.find(a).name.empty();
    CHECK(early == 0);
    SetEvent(service->open.get());
    CHECK(service->settled(4));
    CHECK(eventually([&] { return told > 0; }) && toldOn != GetCurrentThreadId());
    CHECK(cache.find(named).name == L"host.example" && cache.find(named).confirmed &&
          cache.find(six).name == L"six.example" && !cache.find(six).confirmed);
    CHECK(cache.find(nameless).name.empty() && cache.find(failing).name.empty());
    for (const IpAddr& a : {named, nameless, failing, six})
        expect(service->askedCount(a) == 1, ipText(a) + L" was looked up once",
               format(L"%zu times", service->askedCount(a)));
    expect(service->askedCount() == 4, L"and nothing else was looked up",
           format(L"%zu questions", service->askedCount()));

    // As text. The IPv4 address inside an IPv6 one is the same address.
    const u8 field[16] = {0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5},
             mapped[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 192, 0, 2, 1};
    CHECK(cache.lookup(field, true) == L"six.example (unconfirmed)" && cache.lookup(mapped, true) == L"host.example");
    CHECK(service->askedCount() == 4);

    // A failure is asked about again soon, a missing name later, and a name stays while it is checked again.
    service->clock += kMinute;
    for (const IpAddr& a : {named, nameless, failing})
        cache.find(a);
    CHECK(eventually([&] { return service->askedCount(failing) == 2; }));
    CHECK(service->askedCount(named) == 1 && service->askedCount(nameless) == 1);
    service->answer(named, DnsCache::Outcome::Failed);
    service->clock += kDay;
    ResetEvent(service->open.get());
    CHECK(cache.find(named).name == L"host.example" && cache.find(nameless).name.empty());
    CHECK(eventually([&] { return service->askedCount(named) == 2; }));
    CHECK(cache.find(named).name == L"host.example");
    SetEvent(service->open.get());
    CHECK(eventually([&] { return service->askedCount(nameless) == 2; }) && service->settled(1));
    CHECK(cache.find(named).name == L"host.example");   // (the second answer was a failure: the name we had is kept)
}

// The name of an address is chosen by whoever owns the address.
void testHostileNames() {
    const auto service = std::make_shared<FakeService>();
    const std::wstring tooLong = std::wstring(63, L'a') + L"." + std::wstring(63, L'b') + L"." +
                                 std::wstring(63, L'c') + L"." + std::wstring(63, L'd') + L".example",
                       longLabel(64, L'x');
    const wchar_t* names[] = {L"",
                              L" ",
                              L"a b.example",
                              L"evil\x1b[31m.example",
                              L"line\nbreak.example",
                              L"p\u0430ypal.example",
                              L"a..example",
                              L".example",
                              L"=cmd|'/c calc'!A1",
                              L"name\x202Egpj.exe",
                              tooLong.c_str(),
                              longLabel.c_str()};
    u8 last = 0;
    for (const wchar_t* name : names)
        service->answer(v4(198, 51, 100, ++last), DnsCache::Outcome::Name, name);
    service->answer(v4(198, 51, 100, 200), DnsCache::Outcome::Name, L"good-host_1.example");
    DnsCache cache(optionsFor(service));
    for (u8 i = 1; i <= last; ++i)
        cache.find(v4(198, 51, 100, i));
    // (one that is fine)
    CHECK(eventually([&] { return cache.find(v4(198, 51, 100, 200)).name == L"good-host_1.example"; }));
    CHECK(service->settled(size_t(last) + 1));
    for (u8 i = 1; i <= last; ++i) {
        const std::wstring shown = cache.find(v4(198, 51, 100, i)).name;
        expect(shown.empty(), format(L"an answer that is no host name is not shown (%u)", i), shown);
    }
}

// The computer behind an address is asked itself only when that was allowed, and only on the local network.
void testAskingPeers() {
    for (const bool allowed : {false, true}) {
        const auto service = std::make_shared<FakeService>();
        DnsCache::Options options = optionsFor(service);
        options.askPeers = allowed;
        DnsCache cache(std::move(options));
        const IpAddr near1 = v4(192, 168, 77, 5), far1 = v4(203, 0, 113, 5);
        cache.find(near1);
        cache.find(far1);
        const size_t wanted = allowed ? 3 : 2;
        CHECK(eventually([&] { return service->askedCount() >= wanted; }));
        cache.find(near1);
        Sleep(200);   // time for a question that should not come
        std::lock_guard lk(service->mu);
        const auto peers = std::count_if(service->asked.begin(), service->asked.end(),
                                         [](const FakeService::Question& q) { return q.askPeer; });
        const bool nearOnly =
            std::all_of(service->asked.begin(), service->asked.end(),
                        [&](const FakeService::Question& q) { return !q.askPeer || q.address == near1; });
        expect(service->asked.size() == wanted && peers == (allowed ? 1 : 0) && nearOnly,
               allowed ? L"allowed: the neighbour is asked, the far computer is not"
                       : L"not allowed: no computer is asked");
    }
}

void testManyAddresses() {
    const auto service = std::make_shared<FakeService>();
    ResetEvent(service->open.get());
    DnsCache cache(optionsFor(service));
    const auto address = [](int i) {
        return v4(10, 1, static_cast<u8>(i >> 8), static_cast<u8>(i));
    };
    // Far more than a computer talks to, with a service that does not answer: every call returns.
    for (int i = 0; i < 20000; ++i)
        cache.find(address(i));
    CHECK(eventually([&] { return service->askedCount() > 0; }));
    {
        std::lock_guard lk(service->mu);
        expect(service->mostInside <= 4, L"only a few look-ups run at once", format(L"%d", service->mostInside));
    }
    SetEvent(service->open.get());
    CHECK(eventually(
        [&] {
            std::lock_guard lk(service->mu);
            return service->inside == 0 && service->asked.size() > 100;
        },
        60000));
    // And afterwards the cache still takes new ones.
    const IpAddr late = v4(192, 0, 2, 99);
    service->answer(late, DnsCache::Outcome::Name, L"late.example");
    CHECK(eventually([&] { return cache.find(late).name == L"late.example"; }, 60000));
}

// A cache that goes while look-ups hang neither waits for them nor is called by them afterwards.
void testNameCacheEnd() {
    const auto service = std::make_shared<FakeService>();
    ResetEvent(service->open.get());
    service->answer(v4(192, 0, 2, 1), DnsCache::Outcome::Name, L"host.example");
    std::atomic<int> told{0};
    {
        DnsCache::Options options = optionsFor(service);
        options.onResolved = [&told] {
            ++told;
        };
        auto cache = std::make_unique<DnsCache>(std::move(options));
        for (u8 i = 1; i <= 50; ++i)
            cache->find(v4(192, 0, 2, i));
        CHECK(eventually([&] { return service->askedCount() > 0; }));
        std::atomic<bool> gone{false};
        std::thread destroyer([&] {
            cache.reset();
            gone = true;
        });
        const bool atOnce = eventually([&] { return gone.load(); });
        SetEvent(service->open.get());   // (before join: a destructor that waits must not hang the test)
        destroyer.join();
        CHECK(atOnce);
    }
    // The look-ups that were given up finish by themselves and let go of all they held.
    CHECK(eventually([&] { return service.use_count() == 1; }));
    CHECK(told == 0);

    // The notification can be handed to another thread, and be replaced while the cache lives.
    std::mutex mu;
    std::vector<std::function<void()>> posted;
    std::atomic<int> second{0};
    DnsCache::Options options = optionsFor(service);
    options.post = [&](std::function<void()> fn) {
        std::lock_guard lk(mu);
        posted.push_back(std::move(fn));
    };
    options.onResolved = [&told] {
        ++told;
    };
    DnsCache cache(std::move(options));
    cache.onResolved = [&second] {
        ++second;
    };
    cache.find(v4(192, 0, 2, 1));
    CHECK(eventually([&] {
        std::lock_guard lk(mu);
        return !posted.empty();
    }));
    CHECK(second == 0);   // not called behind the back of the thread that is to call it
    {
        std::lock_guard lk(mu);
        for (const auto& fn : posted)
            fn();
    }
    CHECK(second > 0 && told == 0);
}

// ---------------------------------------------------------------- netstat
// A row of "netstat -ano" by what is the same in every language: protocol, addresses, process.
std::set<std::string> netstatRows(const std::string& text, std::multiset<std::string>* all = nullptr) {
    std::set<std::string> rows;
    for (const auto& line : split(widenAnsi(text), L'\n')) {
        std::wstring plain = line;
        for (wchar_t& c : plain)
            if (c == L'\t' || c == L'\r') c = L' ';
        const auto words = split(plain, L' ');
        if (words.size() < 4 || (words[0] != L"TCP" && words[0] != L"UDP")) continue;
        // (The peer of a UDP socket that has one is not in the table this program reads.)
        const std::string row = narrow(words[0] + L" " + words[1] + L" " +
                                       (words[0] == L"UDP" ? std::wstring(L"*:*") : words[2]) + L" " + words.back());
        rows.insert(row);
        if (all) all->insert(row);
    }
    return rows;
}
std::string netstatRow(const Connection& c) {
    std::wstring s = c.isTcp() ? L"TCP " : L"UDP ";
    s += connLocalAddress(c) + L":" + std::to_wstring(c.localPort) + L" ";
    if (!c.isTcp())
        s += L"*:*";
    else if (c.isListening())
        s += c.isV6() ? L"[::]:0" : L"0.0.0.0:0";
    else
        s += connRemoteAddress(c) + L":" + std::to_wstring(c.remotePort);
    return narrow(s + L" " + std::to_wstring(c.pid));
}

void testNetstatOwn() {
    const Winsock winsock;
    const Sockets four(AF_INET), six(AF_INET6);
    if (!four.complete()) abandon(L"no sockets on the loopback address: " + four.why);
    const auto rows = enumConnections();
    const ToolOutput out = runTool(L"netstat.exe", L"-ano", 60000);
    const auto theirs = netstatRows(out.text);
    if (!out.ran || theirs.empty())
        return skip(L"our own sockets in netstat", out.ran ? std::wstring(L"netstat listed nothing") : out.why);
    for (const bool v6Kind : {false, true}) {
        if (v6Kind && !six.complete()) {
            skip(L"IPv6 sockets in netstat", six.why);
            continue;
        }
        for (const auto& e : endpointsOf(v6Kind ? six : four, v6Kind)) {
            const auto c = findOurs(rows, e);
            const std::string row = c ? netstatRow(*c) : std::string();
            expect(c && theirs.contains(row),
                   std::wstring(v6Kind ? L"IPv6: " : L"IPv4: ") + e.what +
                       L" is in netstat with the same addresses and process",
                   widen(row));
        }
    }
}

// All rows of the computer against netstat's. Sockets come and go while the two read their tables, so
// a few rows always differ: this is why the case is left out by default.
void testNetstatAll() {
    const auto before = enumConnections();
    const ToolOutput out = runTool(L"netstat.exe", L"-ano", 60000);
    const auto after = enumConnections();
    std::multiset<std::string> theirs, first, second;
    netstatRows(out.text, &theirs);
    if (!out.ran || theirs.empty())
        return skip(L"the comparison with netstat", out.ran ? std::wstring(L"netstat listed nothing") : out.why);
    for (const auto& c : before)
        first.insert(netstatRow(c));
    for (const auto& c : after)
        second.insert(netstatRow(c));
    size_t missing = 0, extra = 0;
    for (const auto& s : std::set<std::string>(theirs.begin(), theirs.end())) {
        const size_t want = theirs.count(s), have = std::max(first.count(s), second.count(s));
        if (have >= want) continue;
        missing += want - have;
        if (missing <= 15) note(L"netstat only: %s", widen(s).c_str());
    }
    for (const auto& s : std::set<std::string>(first.begin(), first.end())) {
        const size_t have = std::min(first.count(s), second.count(s)), want = theirs.count(s);
        if (have <= want) continue;
        extra += have - want;
        if (extra <= 15) note(L"ours only: %s", widen(s).c_str());
    }
    const std::wstring found =
        format(L"%zu rows in netstat, %zu of them missing here, %zu here that netstat does not have", theirs.size(),
               missing, extra);
    expect(missing * 50 <= theirs.size() && extra * 50 <= theirs.size(),
           L"the table agrees with netstat but for sockets that came or went", found);
}

// ---------------------------------------------------------------- real look-ups
void testRealLookups() {
    // Names of other people's addresses: whether they have one, and which, is not ours to demand.
    const IpAddr addresses[] = {v4(8, 8, 8, 8), v4(1, 1, 1, 1), v4(9, 9, 9, 9), v6("2001:4860:4860::8888")};
    std::atomic<int> told{0};
    DnsCache::Options options;
    options.onResolved = [&told] {
        ++told;
    };
    DnsCache cache(std::move(options));
    const auto named = [&] {
        return std::count_if(std::begin(addresses), std::end(addresses),
                             [&](const IpAddr& a) { return !cache.find(a).name.empty(); });
    };
    if (!eventually([&] { return named() > 0; }, 30000))
        return skip(L"real names of public addresses",
                    L"none of them could be looked up: no network, or no reverse look-ups here");
    eventually([&] { return named() == static_cast<ptrdiff_t>(std::size(addresses)); }, 10000);
    for (const IpAddr& a : addresses) {
        const DnsCache::Host host = cache.find(a);
        note(L"%s -> %s%s", ipText(a).c_str(), host.name.empty() ? L"(no name)" : host.name.c_str(),
             host.confirmed || host.name.empty() ? L"" : L" (unconfirmed)");
    }
    CHECK(eventually([&] { return told > 0; }));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(
        argc, argv, L"netconn_test",
        {{L"names", L"names of states, protocols and ports", testNames},
         {L"addresses", L"addresses as text", testAddresses},
         {L"identity", L"what makes two rows the same endpoint", testIdentity},
         {L"own", L"sockets of this program in the table", testOwnSockets},
         {L"shared-port", L"two sockets on one port", testSharedPort},
         {L"table", L"what holds for every row", testWholeTable},
         {L"close", L"closing a connection of this program", testClosing},
         {L"dns", L"host names: asked once, kept, asked again", testNameCache},
         {L"dns-hostile", L"host names that are none", testHostileNames},
         {L"dns-peers", L"asking the computer itself", testAskingPeers},
         {L"dns-many", L"thousands of addresses", testManyAddresses},
         {L"dns-end", L"a cache that goes while look-ups hang", testNameCacheEnd},
         {L"netstat-own", L"this program's sockets as netstat lists them", testNetstatOwn},
         {L"netstat", L"the whole table next to netstat's", testNetstatAll,
          L"it compares two readings of a table that changes meanwhile"},
         {L"dns-real", L"names of public addresses", testRealLookups, L"it asks name servers on the Internet"}});
}
