// TCP/UDP endpoint table with owning process (TCPView / Resource Monitor network tab).
// (Names for the remote addresses: core/netconn_dns.h.)
#pragma once

#include "core/common.h"
#include "core/netconn_dns.h"

namespace tw {

struct Connection {
    enum class Proto : u8 { TCP4, TCP6, UDP4, UDP6 };
    using enum Proto;                   // Connection::TCP4
    static constexpr u32 kListen = 2;   // MIB_TCP_STATE_LISTEN

    Proto proto = TCP4;
    u32 pid = 0;
    u8 localAddr[16] = {};    // IPv4 uses the first 4 bytes (network order)
    u8 remoteAddr[16] = {};   // zero for UDP and listening sockets
    u16 localPort = 0;        // host byte order
    u16 remotePort = 0;
    u32 localScope = 0, remoteScope = 0;   // IPv6 scope ids
    u32 state = 0;                         // MIB_TCP_STATE (1..12); 0 for UDP
    u64 createTime = 0;                    // FILETIME of socket creation, 0 if unknown
    // Which one, among rows of one reading that are the same in every other field: 0 for the first as
    // Windows lists them, 1 for the next. Two sockets that one process binds to the same address and
    // port (SO_REUSEADDR) can come as two rows with nothing between them, the creation time included.
    u16 twin = 0;

    bool isTcp() const { return proto == TCP4 || proto == TCP6; }
    bool isV6() const { return proto == TCP6 || proto == UDP6; }
    bool isListening() const { return isTcp() && state == kListen; }
    // The same endpoint, perhaps read at different times: everything but the state, which changes while
    // a connection lives. No two rows of one reading are equal (see `twin`).
    bool operator==(const Connection& o) const;
    // A hash of what == compares. Different endpoints nearly always have different ones - nearly:
    // where rows are matched with each other, == decides.
    u64 key() const;
};
struct ConnectionHash {
    size_t operator()(const Connection& c) const { return static_cast<size_t>(c.key()); }
};

// Reads the endpoint tables. It keeps its buffer between reads: whoever reads again and again (a page that
// refreshes) keeps one of these and hands it to the thread that does the reading, one read at a time.
class ConnectionReader {
public:
    // Where the four tables come from: fills `buffer` with the one for `which`, a MIB_..TABLE_OWNER_MODULE,
    // the way the functions of iphlpapi do. `size` is what fits, and receives what it takes. Returns a
    // Windows error; ERROR_INSUFFICIENT_BUFFER: ask again with more room.
    using TableSource = std::function<DWORD(Connection::Proto which, void* buffer, DWORD& size)>;

    ConnectionReader() = default;   // this computer's
    // for a test: tables it has made
    explicit ConnectionReader(TableSource source) : source_(std::move(source)) {}

    // Replaces `out` with all TCP and UDP endpoints (IPv4 and IPv6) and the processes that own them.
    // Works without administrator rights. Returns 0, or the Windows error of the first table that could not be
    // read: `out` then has the rows of the others, and an endpoint that is missing from it has not
    // necessarily gone.
    u32 read(std::vector<Connection>& out);

private:
    void numberTwins(std::vector<Connection>& rows);
    TableSource source_;   // empty: this computer
    std::vector<u8> buf_;
    std::vector<std::pair<u64, u32>> order_;   // numberTwins: key and place of every row (kept between reads)
    size_t lastCount_ = 0;
};
// One read. `error` receives what ConnectionReader::read returns.
std::vector<Connection> enumConnections(u32* error = nullptr);

// "192.168.1.5", "[fe80::1%12]", "0.0.0.0" or "[::]" for every address
std::wstring connLocalAddress(const Connection& c);
std::wstring connRemoteAddress(const Connection& c);   // empty for UDP / listening

// Names for display. Never null: "" when there is none.
const wchar_t* tcpStateName(u32 state);               // "Established", "Listen", "Time wait", ...
const wchar_t* protoName(Connection::Proto p);        // "TCP", "TCPv6", "UDP", "UDPv6"
const wchar_t* portServiceName(u16 port, bool tcp);   // "https", "dns", ...

// ---------------------------------------------------------------- closing a connection
enum class CloseResult : u8 {
    Closed,
    NotPossible,   // Windows closes IPv4 TCP connections only
    Gone,          // it had ended already
    NeedsAdmin,
    Failed,
};
struct CloseOutcome {
    CloseResult result = CloseResult::Failed;
    u32 error = 0;          // the Windows error behind NeedsAdmin and Failed
    std::wstring message;   // a sentence for the user; empty when closed
};
// Whether closeConnection() can do anything for this row at all.
bool canCloseConnection(const Connection& c);
// Forcibly closes a TCP connection (SetTcpEntry; needs administrator rights), if it is still the one that
// was listed: the table is read again first.
CloseOutcome closeConnection(const Connection& c);

}   // namespace tw
