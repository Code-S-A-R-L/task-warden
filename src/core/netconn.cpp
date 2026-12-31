// TCP/UDP endpoint table (IP Helper): reading it, naming what is in it, closing a connection.
#include "core/netconn.h"

// Windows' headers, in the order in which they build on each other.
// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
// clang-format on

#include <cstddef>

namespace tw {

static_assert(Connection::kListen == MIB_TCP_STATE_LISTEN);

namespace {

constexpr u64 kFnvOffset = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

inline u64 fnv1a(u64 h, const void* data, size_t n) {
    const u8* p = static_cast<const u8*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= kFnvPrime;
    }
    return h;
}

// ---------------------------------------------------------------- reading the tables
constexpr size_t kFirstTableBytes = 64 * 1024;        // enough for a few hundred rows on the first try
constexpr size_t kMaxTableBytes = 64 * 1024 * 1024;   // some 400,000 rows: more is a mistake somewhere
constexpr size_t kSpareRows = 32;                     // rows that may have come since the last read
constexpr int kTableTries = 8;

// The IP Helper tables keep ports in network byte order in the low word of a DWORD.
inline u16 hostPort(DWORD netPort) {
    return _byteswap_ushort(static_cast<u16>(netPort));
}

// The tables of this computer.
DWORD tableOfWindows(Connection::Proto which, void* buffer, DWORD& size) {
    switch (which) {
        case Connection::TCP4: return GetExtendedTcpTable(buffer, &size, FALSE, AF_INET, TCP_TABLE_OWNER_MODULE_ALL, 0);
        case Connection::TCP6:
            return GetExtendedTcpTable(buffer, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_MODULE_ALL, 0);
        case Connection::UDP4: return GetExtendedUdpTable(buffer, &size, FALSE, AF_INET, UDP_TABLE_OWNER_MODULE, 0);
        case Connection::UDP6: return GetExtendedUdpTable(buffer, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_MODULE, 0);
    }
    return ERROR_INVALID_PARAMETER;
}

// Fetches a table into buf. The tables are live, so the size reported by one call can already be too
// small for the next: retry with headroom.
DWORD fetchTable(std::vector<u8>& buf, const ConnectionReader::TableSource& source, Connection::Proto which) {
    for (int attempt = 0; attempt < kTableTries; ++attempt) {
        DWORD size = static_cast<DWORD>(buf.size());
        const DWORD rc = source(which, buf.data(), size);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return rc;
        const size_t next = size_t(size) + size / 4 + 4096;
        if (next > kMaxTableBytes) break;
        buf.resize(next);
    }
    return ERROR_INSUFFICIENT_BUFFER;
}

// Row count of the table in buf, clamped to what the buffer can actually hold.
template <class Table>
DWORD rowCount(const std::vector<u8>& buf) {
    const auto* t = reinterpret_cast<const Table*>(buf.data());
    const size_t fit = (buf.size() - offsetof(Table, table)) / sizeof(t->table[0]);
    return static_cast<DWORD>(std::min<size_t>(t->dwNumEntries, fit));
}

// One row of each of the four tables. What all rows share, and what TCP rows share, is written once.
template <class Row>
Connection common(Connection::Proto proto, const Row& r) {
    Connection c;
    c.proto = proto;
    c.pid = r.dwOwningPid;
    c.localPort = hostPort(r.dwLocalPort);
    c.createTime = static_cast<u64>(r.liCreateTimestamp.QuadPart);
    return c;
}
// The state, and whether there is a remote end: a listener's remote fields are meaningless (and not always zero).
template <class Row>
bool hasRemoteEnd(Connection& c, const Row& r) {
    c.state = r.dwState;
    if (c.isListening()) return false;
    c.remotePort = hostPort(r.dwRemotePort);
    return true;
}
Connection toConnection(const MIB_TCPROW_OWNER_MODULE& r) {
    Connection c = common(Connection::TCP4, r);
    memcpy(c.localAddr, &r.dwLocalAddr, 4);
    if (hasRemoteEnd(c, r)) memcpy(c.remoteAddr, &r.dwRemoteAddr, 4);
    return c;
}
Connection toConnection(const MIB_TCP6ROW_OWNER_MODULE& r) {
    Connection c = common(Connection::TCP6, r);
    memcpy(c.localAddr, r.ucLocalAddr, 16);
    c.localScope = r.dwLocalScopeId;
    if (hasRemoteEnd(c, r)) {
        memcpy(c.remoteAddr, r.ucRemoteAddr, 16);
        c.remoteScope = r.dwRemoteScopeId;
    }
    return c;
}
Connection toConnection(const MIB_UDPROW_OWNER_MODULE& r) {
    Connection c = common(Connection::UDP4, r);
    memcpy(c.localAddr, &r.dwLocalAddr, 4);
    return c;
}
Connection toConnection(const MIB_UDP6ROW_OWNER_MODULE& r) {
    Connection c = common(Connection::UDP6, r);
    memcpy(c.localAddr, r.ucLocalAddr, 16);
    c.localScope = r.dwLocalScopeId;
    return c;
}

template <class Table>
DWORD readTable(std::vector<u8>& buf, std::vector<Connection>& out, const ConnectionReader::TableSource& source,
                Connection::Proto which) {
    const DWORD rc = fetchTable(buf, source, which);
    if (rc == ERROR_NOT_SUPPORTED) return NO_ERROR;   // this address family is not installed: it has no endpoints
    if (rc != NO_ERROR) return rc;
    const auto* t = reinterpret_cast<const Table*>(buf.data());
    const DWORD n = rowCount<Table>(buf);
    for (DWORD i = 0; i < n; ++i)
        out.push_back(toConnection(t->table[i]));
    return NO_ERROR;
}

std::wstring addressString(const u8 (&addr)[16], bool v6, u32 scope) {
    // The address as the table has it: an IPv4 address inside an IPv6 row stays visible as one.
    IpAddr a;
    a.v6 = v6;
    std::copy(addr, addr + (v6 ? 16 : 4), a.bytes.begin());
    if (!v6) return ipText(a);
    return L"[" + ipText(a) + (scope ? L"%" + std::to_wstring(scope) : std::wstring()) + L"]";
}

// ---------------------------------------------------------------- port names
enum : u8 { kTcp = 1, kUdp = 2, kBoth = 3 };
struct PortName {
    u16 port;
    u8 protos;
    const wchar_t* name;
};
// Sorted by port (checked below). A port may appear twice when its TCP and UDP uses differ.
constexpr PortName kPortNames[] = {
    {7, kBoth, L"echo"},
    {20, kTcp, L"ftp-data"},
    {21, kTcp, L"ftp"},
    {22, kTcp, L"ssh"},
    {23, kTcp, L"telnet"},
    {25, kTcp, L"smtp"},
    {43, kTcp, L"whois"},
    {53, kBoth, L"dns"},
    {67, kUdp, L"dhcp-server"},
    {68, kUdp, L"dhcp-client"},
    {69, kUdp, L"tftp"},
    {80, kTcp, L"http"},
    {88, kBoth, L"kerberos"},
    {110, kTcp, L"pop3"},
    {111, kBoth, L"sunrpc"},
    {119, kTcp, L"nntp"},
    {123, kUdp, L"ntp"},
    {135, kBoth, L"epmap"},
    {137, kUdp, L"netbios-ns"},
    {138, kUdp, L"netbios-dgm"},
    {139, kTcp, L"netbios-ssn"},
    {143, kTcp, L"imap"},
    {161, kUdp, L"snmp"},
    {162, kUdp, L"snmp-trap"},
    {179, kTcp, L"bgp"},
    {389, kBoth, L"ldap"},
    {443, kBoth, L"https"},
    {445, kTcp, L"microsoft-ds"},
    {464, kBoth, L"kpasswd"},
    {465, kTcp, L"smtps"},
    {500, kUdp, L"isakmp"},
    {514, kUdp, L"syslog"},
    {515, kTcp, L"printer"},
    {546, kUdp, L"dhcpv6-client"},
    {547, kUdp, L"dhcpv6-server"},
    {554, kTcp, L"rtsp"},
    {587, kTcp, L"submission"},
    {593, kTcp, L"http-rpc-epmap"},
    {631, kBoth, L"ipp"},
    {636, kTcp, L"ldaps"},
    {853, kBoth, L"dns-over-tls"},
    {873, kTcp, L"rsync"},
    {902, kTcp, L"vmware-auth"},
    {990, kTcp, L"ftps"},
    {993, kTcp, L"imaps"},
    {995, kTcp, L"pop3s"},
    {1080, kTcp, L"socks"},
    {1194, kBoth, L"openvpn"},
    {1433, kTcp, L"ms-sql"},
    {1434, kUdp, L"ms-sql-monitor"},
    {1521, kTcp, L"oracle"},
    {1701, kUdp, L"l2tp"},
    {1723, kTcp, L"pptp"},
    {1801, kTcp, L"msmq"},
    {1883, kTcp, L"mqtt"},
    {1900, kUdp, L"ssdp"},
    {2049, kBoth, L"nfs"},
    {2179, kTcp, L"vmrdp"},
    {2375, kTcp, L"docker"},
    {2376, kTcp, L"docker-tls"},
    {2869, kTcp, L"upnp-events"},
    {3128, kTcp, L"http-proxy"},
    {3260, kTcp, L"iscsi"},
    {3268, kTcp, L"ldap-gc"},
    {3269, kTcp, L"ldaps-gc"},
    {3306, kTcp, L"mysql"},
    {3389, kBoth, L"rdp"},
    {3478, kBoth, L"stun"},
    {3702, kUdp, L"wsd"},
    {4500, kUdp, L"ipsec-nat-t"},
    {5060, kBoth, L"sip"},
    {5061, kTcp, L"sips"},
    {5222, kTcp, L"xmpp"},
    {5353, kUdp, L"mdns"},
    {5355, kBoth, L"llmnr"},
    {5357, kTcp, L"wsdapi"},
    {5358, kTcp, L"wsdapi-s"},
    {5432, kTcp, L"postgres"},
    {5672, kTcp, L"amqp"},
    {5900, kTcp, L"vnc"},
    {5985, kTcp, L"winrm"},
    {5986, kTcp, L"winrm-s"},
    {6379, kTcp, L"redis"},
    {6443, kTcp, L"kubernetes"},
    {7680, kTcp, L"delivery-opt"},
    {8000, kTcp, L"http-alt"},
    {8080, kTcp, L"http-alt"},
    {8443, kTcp, L"https-alt"},
    {8883, kTcp, L"mqtts"},
    {8888, kTcp, L"http-alt"},
    {9092, kTcp, L"kafka"},
    {9100, kTcp, L"jetdirect"},
    {9200, kTcp, L"elasticsearch"},
    {11211, kBoth, L"memcached"},
    {27017, kTcp, L"mongodb"},
    {47001, kTcp, L"winrm"},
    {51820, kUdp, L"wireguard"},
};

constexpr bool portNamesSorted() {
    for (size_t i = 1; i < std::size(kPortNames); ++i)
        if (kPortNames[i - 1].port > kPortNames[i].port) return false;
    return true;
}
static_assert(portNamesSorted(), "kPortNames must be sorted by port for the binary search");

}   // namespace

// ================================================================ Connection
bool Connection::operator==(const Connection& o) const {
    return proto == o.proto && pid == o.pid && localPort == o.localPort && remotePort == o.remotePort &&
           localScope == o.localScope && remoteScope == o.remoteScope && createTime == o.createTime && twin == o.twin &&
           memcmp(localAddr, o.localAddr, sizeof(localAddr)) == 0 &&
           memcmp(remoteAddr, o.remoteAddr, sizeof(remoteAddr)) == 0;
}

u64 Connection::key() const {
    u64 h = kFnvOffset;
    const u8 p = static_cast<u8>(proto);
    h = fnv1a(h, &p, sizeof(p));
    h = fnv1a(h, &pid, sizeof(pid));
    h = fnv1a(h, localAddr, sizeof(localAddr));
    h = fnv1a(h, &localScope, sizeof(localScope));
    h = fnv1a(h, &localPort, sizeof(localPort));
    h = fnv1a(h, remoteAddr, sizeof(remoteAddr));
    h = fnv1a(h, &remoteScope, sizeof(remoteScope));
    h = fnv1a(h, &remotePort, sizeof(remotePort));
    // One process can bind the same UDP address:port several times (SO_REUSEADDR, e.g. mDNS): the
    // creation time usually tells those rows apart, and their place among their like when it does not.
    h = fnv1a(h, &createTime, sizeof(createTime));
    h = fnv1a(h, &twin, sizeof(twin));
    return h;
}

// Gives every row that has an equal before it the number of those before it. Equal rows are rare:
// they are found by sorting the keys, and only rows whose keys agree are compared.
void ConnectionReader::numberTwins(std::vector<Connection>& rows) {
    order_.clear();
    order_.reserve(rows.size());
    for (u32 i = 0; i < rows.size(); ++i)
        order_.emplace_back(rows[i].key(), i);
    std::sort(order_.begin(), order_.end());
    for (size_t first = 0; first < order_.size();) {
        size_t end = first + 1;
        while (end < order_.size() && order_[end].first == order_[first].first)
            ++end;
        // (Later rows of the run are compared with earlier ones as those were read: their numbers are set last.)
        for (size_t i = end; i-- > first + 1;) {
            const Connection& row = rows[order_[i].second];
            u16 before = 0;
            for (size_t j = first; j < i; ++j)
                before += rows[order_[j].second] == row;
            rows[order_[i].second].twin = before;
        }
        first = end;
    }
}

u32 ConnectionReader::read(std::vector<Connection>& out) {
    out.clear();
    if (!source_) {
        // the network helper library is missing: no connection list
        if (!haveDll(L"iphlpapi.dll")) return ERROR_MOD_NOT_FOUND;
        source_ = tableOfWindows;
    }
    // One table that cannot be read does not keep the others from being shown.
    u32 firstError = NO_ERROR;
    const auto note = [&firstError](DWORD rc) {
        if (rc != NO_ERROR && firstError == NO_ERROR) firstError = rc;
    };
    try {
        if (buf_.empty()) buf_.resize(kFirstTableBytes);
        out.reserve(lastCount_ + kSpareRows);
        note(readTable<MIB_TCPTABLE_OWNER_MODULE>(buf_, out, source_, Connection::TCP4));
        note(readTable<MIB_TCP6TABLE_OWNER_MODULE>(buf_, out, source_, Connection::TCP6));
        note(readTable<MIB_UDPTABLE_OWNER_MODULE>(buf_, out, source_, Connection::UDP4));
        note(readTable<MIB_UDP6TABLE_OWNER_MODULE>(buf_, out, source_, Connection::UDP6));
        numberTwins(out);
        lastCount_ = out.size();
    } catch (const std::bad_alloc&) {
        note(ERROR_NOT_ENOUGH_MEMORY);   // `out` has what was gathered so far
    }
    return firstError;
}

std::vector<Connection> enumConnections(u32* error) {
    std::vector<Connection> out;
    const u32 rc = ConnectionReader().read(out);
    if (error) *error = rc;
    return out;
}

std::wstring connLocalAddress(const Connection& c) {
    return addressString(c.localAddr, c.isV6(), c.localScope);
}

std::wstring connRemoteAddress(const Connection& c) {
    if (!c.isTcp() || c.isListening()) return {};
    return addressString(c.remoteAddr, c.isV6(), c.remoteScope);
}

const wchar_t* tcpStateName(u32 state) {
    switch (state) {
        case MIB_TCP_STATE_CLOSED: return L"Closed";
        case MIB_TCP_STATE_LISTEN: return L"Listen";
        case MIB_TCP_STATE_SYN_SENT: return L"SYN sent";
        case MIB_TCP_STATE_SYN_RCVD: return L"SYN received";
        case MIB_TCP_STATE_ESTAB: return L"Established";
        case MIB_TCP_STATE_FIN_WAIT1: return L"FIN wait 1";
        case MIB_TCP_STATE_FIN_WAIT2: return L"FIN wait 2";
        case MIB_TCP_STATE_CLOSE_WAIT: return L"Close wait";
        case MIB_TCP_STATE_CLOSING: return L"Closing";
        case MIB_TCP_STATE_LAST_ACK: return L"Last ACK";
        case MIB_TCP_STATE_TIME_WAIT: return L"Time wait";
        case MIB_TCP_STATE_DELETE_TCB: return L"Delete TCB";
        default: return L"";
    }
}

const wchar_t* protoName(Connection::Proto p) {
    switch (p) {
        case Connection::TCP4: return L"TCP";
        case Connection::TCP6: return L"TCPv6";
        case Connection::UDP4: return L"UDP";
        case Connection::UDP6: return L"UDPv6";
    }
    return L"";
}

const wchar_t* portServiceName(u16 port, bool tcp) {
    const u8 want = tcp ? kTcp : kUdp;
    const PortName* it = std::lower_bound(std::begin(kPortNames), std::end(kPortNames), port,
                                          [](const PortName& p, u16 v) { return p.port < v; });
    for (; it != std::end(kPortNames) && it->port == port; ++it)
        if (it->protos & want) return it->name;
    return L"";
}

// ================================================================ closing a connection
bool canCloseConnection(const Connection& c) {
    // (An IPv4 connection of a socket that serves both families can be listed as an IPv6 one.)
    return c.isTcp() && !c.isListening() && !IpAddr::from(c.localAddr, c.isV6()).v6 &&
           !IpAddr::from(c.remoteAddr, c.isV6()).v6;
}

CloseOutcome closeConnection(const Connection& c) {
    if (!c.isTcp()) return {CloseResult::NotPossible, 0, L"Only TCP connections can be closed."};
    if (c.isListening()) return {CloseResult::NotPossible, 0, L"A listening socket has no connection to close."};
    if (!canCloseConnection(c))
        return {CloseResult::NotPossible, 0, L"Windows provides no API for closing IPv6 TCP connections."};
    if (!haveDll(L"iphlpapi.dll"))
        return {CloseResult::Failed, ERROR_MOD_NOT_FOUND, L"The Windows network helper library is not available."};

    // Windows is told addresses and ports only, and by now those can belong to a later connection, of
    // another program even. So the connection has to be in the table still, with its owner and age.
    const CloseOutcome gone{CloseResult::Gone, ERROR_NOT_FOUND, L"The connection has already ended."};
    std::vector<Connection> now;
    const u32 readError = ConnectionReader().read(now);
    if (std::find(now.begin(), now.end(), c) == now.end()) {
        if (readError == NO_ERROR) return gone;
        return {CloseResult::Failed, readError,
                L"The list of connections could not be read again, so nothing was closed: " + errorMessage(readError)};
    }

    const IpAddr local = IpAddr::from(c.localAddr, c.isV6()), remote = IpAddr::from(c.remoteAddr, c.isV6());
    MIB_TCPROW row{};
    row.dwState = MIB_TCP_STATE_DELETE_TCB;
    memcpy(&row.dwLocalAddr, local.bytes.data(), 4);
    memcpy(&row.dwRemoteAddr, remote.bytes.data(), 4);
    row.dwLocalPort = _byteswap_ushort(c.localPort);
    row.dwRemotePort = _byteswap_ushort(c.remotePort);
    const DWORD rc = SetTcpEntry(&row);
    if (rc == NO_ERROR) return {CloseResult::Closed, 0, {}};
    // Missing rights come back as either of these two codes. With the rights, the second one ("no
    // message text for this") is what a connection gives that ended a moment ago.
    if ((rc == ERROR_ACCESS_DENIED || rc == ERROR_MR_MID_NOT_FOUND) && !isElevated())
        return {CloseResult::NeedsAdmin, rc, L"Access denied: closing a connection requires administrator rights."};
    if (rc == ERROR_MR_MID_NOT_FOUND) return gone;
    return {CloseResult::Failed, rc, errorMessage(rc)};
}

}   // namespace tw
