// tw ports and ping: who is connected to what, and how long the way to a host takes.
#include "cli/cli.h"

#include "core/netconn.h"
#include "core/ping.h"

namespace tw::cli {
namespace {

struct Port {
    std::wstring process, protocol, local;
    std::wstring remote, state, service;
    u32 pid = 0;
    u16 localPort = 0, remotePort = 0;
    u16 twin = 0;   // not 0: another socket of the same program, with the same addresses and ports as a row before it
};

// `snap` (may be null) has the names of the programs. `error`: 0, or the Windows error of a table that
// could not be read (what the others hold is returned).
std::vector<Port> openPorts(const Snapshot* snap, bool listenOnly, const std::wstring& filter, u32& error) {
    std::vector<Port> ports;
    const std::vector<Connection> connections = enumConnections(&error);
    for (const Connection& c : connections) {
        const bool listening = c.isListening() || !c.isTcp();
        if (listenOnly && !listening) continue;
        Port r;
        const ProcRow* p = snap ? snap->find(c.pid) : nullptr;
        r.process = p ? p->id->name : format(L"(%u)", c.pid);
        r.pid = c.pid;
        r.twin = c.twin;
        r.protocol = protoName(c.proto);
        r.local = connLocalAddress(c);
        r.remote = connRemoteAddress(c);
        r.localPort = c.localPort;
        r.remotePort = c.remotePort;
        if (c.isTcp()) r.state = tcpStateName(c.state);
        r.service = portServiceName(listening ? c.localPort : c.remotePort, c.isTcp());
        std::wstring all = r.process + L" " + r.protocol + L" " + r.local + format(L":%u ", r.localPort) + r.remote +
                           format(L":%u ", r.remotePort);
        all += r.state + L" " + r.service + format(L" %u", r.pid);
        if (filter.empty() || containsI(all, filter)) ports.push_back(std::move(r));
    }
    std::stable_sort(ports.begin(), ports.end(),
                     [](const Port& x, const Port& y) { return x.localPort < y.localPort; });
    return ports;
}

std::wstring portsAsJson(const std::vector<Port>& ports) {
    std::vector<std::wstring> items;
    for (const Port& r : ports)
        items.push_back(JsonObject()
                            .text(L"process", r.process)
                            .number(L"pid", r.pid)
                            .text(L"protocol", r.protocol)
                            .text(L"localAddress", r.local)
                            .number(L"localPort", r.localPort)
                            .text(L"remoteAddress", r.remote)
                            .number(L"remotePort", r.remotePort)
                            .text(L"state", r.state)
                            .text(L"service", r.service)
                            .number(L"twin", r.twin)
                            .done());
    return jsonLines(items);
}

std::wstring portsAsTable(const std::vector<Port>& ports) {
    const Table table(
        {{L"PROTO", 7}, {L"LOCAL", 32}, {L"REMOTE", 32}, {L"STATE", 14}, {L"PID", 8, true}, {L"PROCESS", 0, false, 2}});
    std::wstring text = bold(table.header()) + L"\n";
    for (const Port& r : ports) {
        const std::wstring local =
            r.local + format(L":%u", r.localPort) + (r.service.empty() ? std::wstring() : L" (" + r.service + L")");
        const std::wstring remote = r.remote.empty() ? std::wstring() : r.remote + format(L":%u", r.remotePort);
        const std::wstring process = r.twin ? r.process + L"   (one more socket, same address and port)" : r.process;
        text += table.row({r.protocol, local, remote, r.state, format(L"%u", r.pid), process}) + L"\n";
    }
    return text;
}

}   // namespace

Exit cmdPorts(const Args& a) {
    const auto snap = lookOnce();   // (without it the programs have numbers but no names)
    u32 error = 0;
    const std::vector<Port> ports =
        openPorts(snap.get(), a.has(L"listen"), a.pos.empty() ? std::wstring() : a.pos[0], error);
    out(a.has(L"json") ? portsAsJson(ports) : portsAsTable(ports));
    if (!error) return snap ? Exit::Ok : Exit::Failed;
    err(L"these are not all connections: " + errorMessage(error));
    return Exit::Failed;
}

// The round trip the taskbar readout shows, once a second.
Exit cmdPing(const Args& a) {
    const LiveScope live;
    const std::wstring host = safe(a.pos[0]);
    Pinger pinger;
    pinger.start(a.pos[0], 1);
    for (i64 left = a.num(L"seconds", 4); left > 0 && sleepOrStop(1000); --left) {
        switch (pinger.state()) {
            case Pinger::State::Ok:
                out(host + L" (" + safe(pinger.address()) + format(L"): %u ms\n", pinger.milliseconds()));
                break;
            case Pinger::State::NoAnswer: out(host + L" (" + safe(pinger.address()) + L"): no answer\n"); break;
            case Pinger::State::NoAddress: out(host + L": the name could not be looked up\n"); break;
            case Pinger::State::Unavailable:
                out(L"this computer cannot ping: Windows' ICMP functions are not available, or not the memory for "
                    L"them\n");
                break;
            default: out(L"waiting\n"); break;
        }
    }
    const bool answered = pinger.state() == Pinger::State::Ok;
    pinger.stop();
    return answered ? Exit::Ok : Exit::Failed;
}

}   // namespace tw::cli
