// Tests for core/etw_parse.h: decoding the kernel's trace events, the one about processes above all.
// The bytes reach this code through trace files that anybody with administrator rights can write, so
// most of what is tried here is wrong on purpose. And for core/etw_names.h and core/etw_processes.h:
// what the trace remembers of texts and processes. Everything is made up in memory.
#include "harness.h"
#include "samples.h"

#include "core/etw_names.h"
#include "core/etw_parse.h"
#include "core/etw_processes.h"

using namespace tests;
using namespace samples;
using namespace tw::etwparse;

namespace {

constexpr auto event = samples::processEvent;

// From a block of exactly this size, so that a read past the end is a read past the end.
bool parse(u8 opcode, u8 version, const Bytes& b, ProcessEvent& out) {
    const std::unique_ptr<u8[]> exact(new u8[b.empty() ? 1 : b.size()]);
    if (!b.empty()) memcpy(exact.get(), b.data(), b.size());
    return decodeProcess({exact.get(), static_cast<u32>(b.size()), opcode, version}, out);
}

void testWholeEvents() {
    for (const u8 version : {u8(3), u8(4), u8(5)})
        for (const bool withSid : {true, false}) {
            const Bytes b = event(version, withSid, "tool.exe", L"tool.exe --flag \"a b\"");
            for (u8 opcode = 1; opcode <= 4; ++opcode) {
                ProcessEvent p;
                const bool ok = parse(opcode, version, b, p);
                expect(ok && p.pid == 4242 && p.ppid == 17 && p.session == 1 && p.exitStatus == 0xC0000005 &&
                           p.imageName == L"tool.exe" && p.commandLine == L"tool.exe --flag \"a b\"" &&
                           p.sid == (withSid ? L"S-1-5-21-1-2-3-1001" : L""),
                       format(L"version %u, opcode %u, %s account", version, opcode, withSid ? L"with" : L"without"),
                       p.imageName + L" | " + p.commandLine + L" | " + p.sid);
            }
        }
    ProcessEvent p;
    const Bytes b = event(4, true, "tool.exe", L"x");
    CHECK(!parse(0, 4, b, p) && !parse(5, 4, b, p) && !parse(255, 4, b, p));   // other events of the same provider
    CHECK(!decodeProcess({nullptr, 100, 1, 4}, p));
    CHECK(!parse(1, 4, {}, p) && !parse(1, 4, Bytes(35, 0), p));
}

void testDamagedEvents() {
    const Bytes good = event(4, true, "tool.exe", L"tool.exe --flag");
    // Cut short anywhere: what is still there is given back, never more than was in the payload.
    int wrong = 0;
    for (size_t n = 0; n < good.size(); ++n) {
        ProcessEvent p;
        if (!parse(1, 4, Bytes(good.begin(), good.begin() + static_cast<ptrdiff_t>(n)), p)) continue;
        const std::wstring image = L"tool.exe", command = L"tool.exe --flag";
        wrong += p.pid != 4242 || image.compare(0, p.imageName.size(), p.imageName) != 0 ||
                 command.compare(0, p.commandLine.size(), p.commandLine) != 0;
    }
    expect(wrong == 0, L"an event cut short gives the beginning of what it held, or nothing",
           format(L"%d of %zu lengths gave something else", wrong, good.size()));

    // An account whose length runs past the event: neither it nor what would follow can be read.
    for (const u8 count : {u8(16), u8(200), u8(255)}) {
        Bytes b = good;
        b[36 + 16 + 1] = count;
        ProcessEvent p;
        const bool ok = parse(1, 4, b, p);
        expect(!ok || (p.sid.empty() && p.commandLine.size() < good.size()),
               format(L"an account that claims %u parts is not read", count), p.sid);
    }
    // Text without an end stops at the end of the event.
    Bytes open = event(4, false, "tool.exe", L"abc");
    open.resize(open.size() - 2);
    ProcessEvent p;
    CHECK(parse(1, 4, open, p) && p.commandLine == L"abc");
    open.pop_back();   // half a character left over
    CHECK(parse(1, 4, open, p) && p.commandLine == L"ab");

    Random random(5);
    size_t longest = 0;
    int accepted = 0;
    for (int round = 0; round < 20000; ++round) {
        Bytes noise(random.below(160));
        for (u8& v : noise)
            v = random.byte();
        // no account: noise is hardly ever a valid one
        if (round % 2 && noise.size() >= 40) std::fill(noise.begin() + 32, noise.begin() + 40, u8(0));
        ProcessEvent q;
        if (!parse(static_cast<u8>(1 + random.below(4)), static_cast<u8>(random.below(8)), noise, q)) continue;
        ++accepted;
        longest = std::max({longest, q.imageName.size(), q.commandLine.size() * 2});
    }
    expect(accepted > 0 && longest <= 160, L"20000 events of noise: none gives more text than it held",
           format(L"%d accepted, longest text %zu bytes", accepted, longest));
}

void testPieces() {
    const u8 text[] = {'a', 0, 'b', 0, 0, 0, 'c', 0, 'd'};
    CHECK(readWide(text, 9, 0) == L"ab" && readWide(text, 9, 2) == L"b" && readWide(text, 9, 4).empty());
    CHECK(readWide(text, 9, 6) == L"c");   // the odd byte at the end is not half of anything
    CHECK(readWide(text, 9, 8).empty() && readWide(text, 9, 9).empty() && readWide(text, 9, 0xFFFFFFFF).empty() &&
          readWide(text, 0, 0).empty());
    CHECK(readWide(text, 4, 0) == L"ab");

    CHECK(sidText(kSid, sizeof(kSid)) == L"S-1-5-21-1-2-3-1001");
    CHECK(sidText(kSid, sizeof(kSid) - 1).empty() && sidText(kSid, 7).empty() && sidText(kSid, 0).empty());
    const u8 bare[8] = {1, 0, 0, 0, 0, 0, 0, 5};
    CHECK(sidText(bare, 8) == L"S-1-5");
    u8 many[8 + 16 * 4] = {1, 16, 0, 0, 0, 0, 0, 5};   // one part more than an account can have
    CHECK(sidText(many, sizeof(many)).empty());
}

// The other kernel events: each needs a payload of a certain size and is refused with one byte less.
void testOtherEvents() {
    const struct {
        const wchar_t* what;
        u8 opcode, version;
        u32 size;
        bool (*decode)(const Payload&);
    } events[] = {
        {L"a thread that starts", 1, 2, 8,
         [](const Payload& p) {
             ThreadEvent e;
             return decodeThread(p, e);
         }},
        {L"a library that is loaded", 10, 2, 56,
         [](const Payload& p) {
             ImageEvent e;
             return decodeImage(p, e);
         }},
        {L"data sent by TCP", 10, 2, 20,
         [](const Payload& p) {
             NetworkEvent e;
             return decodeNetwork(true, p, e);
         }},
        {L"data sent by TCP over IPv6", 26, 2, 44,
         [](const Payload& p) {
             NetworkEvent e;
             return decodeNetwork(true, p, e);
         }},
        {L"data received by UDP", 11, 2, 20,
         [](const Payload& p) {
             NetworkEvent e;
             return decodeNetwork(false, p, e);
         }},
        {L"a read from a disk", 10, 3, 48,
         [](const Payload& p) {
             DiskEvent e;
             return decodeDisk(p, e);
         }},
        {L"a registry key that is opened", 11, 2, 24,
         [](const Payload& p) {
             RegistryEvent e;
             return decodeRegistry(p, e);
         }},
        {L"the name of a file", 0, 2, 8,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a file that is opened", 64, 3, 32,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a read from a file", 67, 3, 44,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a file that is closed", 66, 3, 28,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a file that is renamed", 71, 3, 40,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a folder that is listed", 72, 3, 40,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
        {L"a request that has ended", 76, 3, 20,
         [](const Payload& p) {
             FileEvent e;
             return decodeFile(p, e);
         }},
    };
    Random random(11);
    int faults = 0;
    for (const auto& e : events) {
        // a read past the end is a read past the end
        const std::unique_ptr<u8[]> exact(new u8[e.size]), less(new u8[e.size - 1]);
        memset(exact.get(), 0x11, e.size);
        memset(less.get(), 0x11, e.size - 1);
        expect(e.decode({exact.get(), e.size, e.opcode, e.version}) &&
                   !e.decode({less.get(), e.size - 1, e.opcode, e.version}) &&
                   !e.decode({nullptr, e.size, e.opcode, e.version}) &&
                   !e.decode({exact.get(), 0, e.opcode, e.version}),
               std::wstring(e.what) + format(L" takes %u bytes", e.size));
        // Any opcode and version with any payload: an answer, whatever it is.
        for (int round = 0; round < 2000; ++round) {
            const u32 size = random.below(80);
            const std::unique_ptr<u8[]> noise(new u8[size ? size : 1]);
            for (u32 i = 0; i < size; ++i)
                noise[i] = random.byte();
            faults +=
                e.decode({noise.get(), size, static_cast<u8>(random.below(100)), static_cast<u8>(random.below(6))}) &&
                size < 8;
        }
    }
    CHECK(faults == 0);   // no event is shorter than eight bytes

    // A connection, field by field: process 4242, 1500 bytes, from 10.0.0.2:50123 to 1.2.3.4:443.
    const u8 sent[] = {0x92, 0x10, 0, 0, 0xDC, 5, 0, 0, 1, 2, 3, 4, 10, 0, 0, 2, 0x01, 0xBB, 0xC3, 0xCB};
    NetworkEvent n;
    CHECK(decodeNetwork(true, {sent, sizeof(sent), 10, 2}, n) && n.op == EvOp::TcpSend && n.pid == 4242 &&
          n.size == 1500 && !n.v6 && n.remotePort == 443 && n.localPort == 50123);
    CHECK(endpointsText(n) == L"10.0.0.2:50123 \u2192 1.2.3.4:443");
    CHECK(!decodeNetwork(true, {sent, sizeof(sent), 26, 2}, n));   // the same bytes are too few for IPv6
}

// Decodes a block of exactly this size, and checks that one byte less is refused.
template <class Event, class Decode>
bool whole(Decode&& decode, u8 opcode, u8 version, const Bytes& b, size_t fixedPart, Event& out) {
    const std::unique_ptr<u8[]> exact(new u8[b.size()]), less(new u8[fixedPart - 1]);
    memcpy(exact.get(), b.data(), b.size());
    memcpy(less.get(), b.data(), fixedPart - 1);
    Event ignored;
    return decode(Payload{exact.get(), static_cast<u32>(b.size()), opcode, version}, out) &&
           !decode(Payload{less.get(), static_cast<u32>(fixedPart - 1), opcode, version}, ignored);
}

// Every decoder with a different number in every field, so that two fields that changed places show.
void testLifeFields() {
    const Bytes thread = layout({{4242, 4}, {77, 4}});
    for (u8 opcode = 1; opcode <= 4; ++opcode) {
        ThreadEvent t;
        expect(whole(decodeThread, opcode, 2, thread, 8, t) && t.op == static_cast<LifeOp>(opcode) && t.pid == 4242 &&
                   t.tid == 77,
               format(L"a thread event, opcode %u", opcode));
    }
    ThreadEvent t;
    CHECK(!decodeThread({thread.data(), 8, 1, 1}, t) && !decodeThread({thread.data(), 8, 0, 2}, t) &&
          !decodeThread({thread.data(), 8, 5, 2}, t));

    Bytes image = layout({{0x7FF611110000, 8},
                          {0x22000, 8},
                          {4242, 4},
                          {0x33, 4},
                          {0x44, 4},
                          {0x55, 4},
                          {0x7FF666660000, 8},
                          {0x71, 4},
                          {0x72, 4},
                          {0x73, 4},
                          {0x74, 4}});
    putWide(image, L"\\Device\\HarddiskVolume3\\x\\tool.exe");
    for (const u8 opcode : {u8(10), u8(2)}) {
        ImageEvent i;
        expect(whole(decodeImage, opcode, 2, image, 56, i) && i.load == (opcode == 10) && i.pid == 4242 &&
                   i.base == 0x7FF611110000 && i.size == 0x22000 &&
                   Payload{image.data(), static_cast<u32>(image.size())}.text(i.pathOffset) ==
                       L"\\Device\\HarddiskVolume3\\x\\tool.exe",
               opcode == 10 ? L"a library that is loaded" : L"a library that is let go");
    }
    ImageEvent i;
    // what is listed when a trace begins or ends
    CHECK(!decodeImage({image.data(), 56, 3, 2}, i) && !decodeImage({image.data(), 56, 4, 2}, i));

    // Processes: older layouts, and a name longer than any file name.
    ProcessEvent p;
    const Bytes process = event(3, true, "tool.exe", L"x");
    CHECK(!parse(1, 2, process, p) && !parse(1, 1, process, p) && !parse(1, 0, process, p));
    CHECK(parse(1, 3, event(3, false, std::string(260, 'n').c_str(), L"x"), p) && p.imageName.size() == 260 &&
          p.commandLine == L"x");
    CHECK(!parse(1, 3, event(3, false, std::string(261, 'n').c_str(), L"x"), p));
}

void testNetworkFields() {
    const auto tcp = [](const Payload& p, NetworkEvent& e) {
        return decodeNetwork(true, p, e);
    };
    const auto udp = [](const Payload& p, NetworkEvent& e) {
        return decodeNetwork(false, p, e);
    };
    const u8 ports[] = {0x01, 0xBB, 0xC3, 0xCB};   // 443 there, 50123 here
    Bytes v4 = layout({{4242, 4}, {1500, 4}}), v6 = v4;
    const u8 addresses[] = {1, 2, 3, 4, 10, 0, 0, 2};
    put(v4, addresses, sizeof(addresses));
    put(v4, ports, sizeof(ports));
    const u8 there[16] = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1},
             here[16] = {0xFE, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    put(v6, there, sizeof(there));
    put(v6, here, sizeof(here));
    put(v6, ports, sizeof(ports));

    const EvOp tcpOps[] = {EvOp::TcpSend,       EvOp::TcpReceive, EvOp::TcpConnect,  EvOp::TcpDisconnect,
                           EvOp::TcpRetransmit, EvOp::TcpAccept,  EvOp::TcpReconnect};
    for (u8 k = 0; k < _countof(tcpOps); ++k) {
        NetworkEvent a, b;
        expect(whole(tcp, static_cast<u8>(10 + k), 2, v4, 20, a) && a.op == tcpOps[k] && !a.v6 && a.pid == 4242 &&
                   a.size == 1500 && a.remotePort == 443 && a.localPort == 50123 &&
                   endpointsText(a) == L"10.0.0.2:50123 \u2192 1.2.3.4:443",
               format(L"TCP over IPv4, opcode %u", 10 + k), endpointsText(a));
        expect(whole(tcp, static_cast<u8>(26 + k), 2, v6, 44, b) && b.op == tcpOps[k] && b.v6 && b.pid == 4242 &&
                   b.size == 1500 && b.remotePort == 443 && b.localPort == 50123 &&
                   endpointsText(b) == L"[fe80::2]:50123 \u2192 [2001:db8::1]:443",
               format(L"TCP over IPv6, opcode %u", 26 + k), endpointsText(b));
    }
    NetworkEvent e;
    CHECK(whole(udp, 10, 2, v4, 20, e) && e.op == EvOp::UdpSend && whole(udp, 11, 2, v4, 20, e) &&
          e.op == EvOp::UdpReceive);
    CHECK(whole(udp, 26, 2, v6, 44, e) && e.op == EvOp::UdpSend && e.v6 && whole(udp, 27, 2, v6, 44, e) &&
          e.op == EvOp::UdpReceive && e.v6);
    int wrong = 0;
    for (int opcode = 0; opcode < 256; ++opcode) {
        const bool known = (opcode >= 10 && opcode <= 16) || (opcode >= 26 && opcode <= 32),
                   knownUdp = opcode == 10 || opcode == 11 || opcode == 26 || opcode == 27;
        const Payload p{v6.data(), static_cast<u32>(v6.size()), static_cast<u8>(opcode), 2};
        wrong += decodeNetwork(true, p, e) != known || decodeNetwork(false, p, e) != knownUdp;
    }
    CHECK(wrong == 0);   // every other opcode is refused
    // Addresses with nothing but zeros in them, at the beginning, at the end and throughout.
    NetworkEvent zeros;
    zeros.v6 = true;
    zeros.remote[0] = 0x20;
    CHECK(endpointsText(zeros) == L"[::]:0 \u2192 [2000::]:0");
    zeros.local[15] = 1;
    CHECK(endpointsText(zeros) == L"[::1]:0 \u2192 [2000::]:0");
}

void testDiskAndRegistryFields() {
    Bytes disk = layout(
        {{3, 4}, {0x10, 4}, {4096, 4}, {0x99, 4}, {0x123456789A, 8}, {0xFFFF8001, 8}, {0xFFFF9001, 8}, {777, 8}});
    for (const bool withThread : {false, true}) {
        if (withThread) put32(disk, 55);
        for (const u8 opcode : {u8(10), u8(11)}) {
            DiskEvent d;
            expect(whole(decodeDisk, opcode, 3, disk, 48, d) && d.read == (opcode == 10) && d.disk == 3 &&
                       d.size == 4096 && d.offset == 0x123456789A && d.fileObject == 0xFFFF8001 &&
                       d.responseTicks == 777 && d.tid == (withThread ? 55u : 0u),
                   format(L"a disk %s of %zu bytes", opcode == 10 ? L"read" : L"write", disk.size()));
        }
    }
    DiskEvent d;
    CHECK(!decodeDisk({disk.data(), 52, 12, 3}, d) && !decodeDisk({disk.data(), 52, 14, 3}, d));

    using Kind = RegistryEvent::Kind;
    Bytes key = layout({{1, 8}, {0xC0000034, 4}, {5, 4}, {0xFFFFA001, 8}});
    putWide(key, L"Software\\Example");
    const struct {
        u8 opcode;
        Kind kind;
        EvOp op;
        bool listed;
    } known[] = {{10, Kind::Operation, EvOp::RegCreateKey, false},
                 {11, Kind::Operation, EvOp::RegOpenKey, false},
                 {12, Kind::Operation, EvOp::RegDeleteKey, false},
                 {13, Kind::Operation, EvOp::RegQueryKey, false},
                 {14, Kind::Operation, EvOp::RegSetValue, false},
                 {15, Kind::Operation, EvOp::RegDeleteValue, false},
                 {16, Kind::Operation, EvOp::RegQueryValue, false},
                 {17, Kind::Operation, EvOp::RegEnumKey, false},
                 {18, Kind::Operation, EvOp::RegEnumValue, false},
                 {19, Kind::Operation, EvOp::RegQueryMultipleValue, false},
                 {20, Kind::Operation, EvOp::RegSetInfo, false},
                 {21, Kind::Operation, EvOp::RegFlush, false},
                 {22, Kind::Name, EvOp::None, false},
                 {23, Kind::NameGone, EvOp::None, false},
                 {24, Kind::Name, EvOp::None, true},
                 {25, Kind::Name, EvOp::None, true},
                 {27, Kind::Operation, EvOp::RegCloseKey, false}};
    for (const auto& k : known) {
        RegistryEvent r;
        expect(whole(decodeRegistry, k.opcode, 2, key, 24, r) && r.kind == k.kind && r.op == k.op &&
                   r.listed == k.listed && r.status == 0xC0000034 && r.index == 5 && r.key == 0xFFFFA001 &&
                   Payload{key.data(), static_cast<u32>(key.size())}.text(r.pathOffset) == L"Software\\Example",
               format(L"a registry event, opcode %u", k.opcode));
    }
    RegistryEvent r;
    CHECK(!decodeRegistry({key.data(), 24, 0, 2}, r) && !decodeRegistry({key.data(), 24, 9, 2}, r) &&
          !decodeRegistry({key.data(), 24, 26, 2}, r) && !decodeRegistry({key.data(), 24, 28, 2}, r));
}

void testFileFields() {
    using Kind = FileEvent::Kind;
    constexpr u64 kIrp = 0xFFFF1001, kObject = 0xFFFF2002, kKey = 0xFFFF3003;
    // The name events have one layout in every version.
    Bytes name = layout({{kObject, 8}});
    putWide(name, L"\\Device\\HarddiskVolume3\\a.txt");
    for (const u8 version : {u8(0), u8(2), u8(3)})
        for (const u8 opcode : {u8(0), u8(32), u8(35), u8(36)}) {
            FileEvent f;
            const bool ok = whole(decodeFile, opcode, version, name, 8, f), gone = opcode == 35;
            expect(ok && f.kind == (gone ? Kind::NameGone : Kind::Name) && f.object == kObject &&
                       f.listed == (opcode == 36) && (gone ? f.pathOffset == 0 : f.pathOffset == 8),
                   format(L"the name of a file, opcode %u, version %u", opcode, version));
        }

    const auto operation = [&](u8 opcode, const Bytes& b, size_t fixedPart, EvOp op, u64 a, u64 second, bool withKey,
                               const std::source_location& at = std::source_location::current()) {
        FileEvent f, old;
        const bool ok = whole(decodeFile, opcode, 3, b, fixedPart, f);
        const bool older = decodeFile({b.data(), static_cast<u32>(b.size()), opcode, 2}, old);
        expect(ok && !older && f.kind == Kind::Operation && f.op == op && f.irp == kIrp && f.object == kObject &&
                   f.key == (withKey ? kKey : 0) && f.tid == 55 && f.a == a && f.b == second &&
                   f.closes == (opcode == 66),
               format(L"a file event, opcode %u", opcode),
               format(L"a=0x%llX b=0x%llX, version 2 %s", f.a, f.b, older ? L"accepted" : L"refused"), at);
        return f;
    };
    Bytes create = layout({{kIrp, 8}, {kObject, 8}, {55, 4}, {0x05000060, 4}, {0x80, 4}, {7, 4}});
    putWide(create, L"\\??\\C:\\a.txt");
    const FileEvent opened = operation(64, create, 32, EvOp::FileCreate, 0x05000060, 0x0000000700000080, false);
    CHECK(Payload{create.data(), static_cast<u32>(create.size())}.text(opened.pathOffset) == L"\\??\\C:\\a.txt");
    const Bytes transfer =
        layout({{0x1234567890, 8}, {kIrp, 8}, {kObject, 8}, {kKey, 8}, {55, 4}, {4096, 4}, {0x9, 4}});
    operation(67, transfer, 44, EvOp::FileRead, 0x1234567890, 4096, true);
    operation(68, transfer, 44, EvOp::FileWrite, 0x1234567890, 4096, true);
    const Bytes simple = layout({{kIrp, 8}, {kObject, 8}, {kKey, 8}, {55, 4}});
    operation(65, simple, 28, EvOp::FileCleanup, 0, 0, true);
    operation(66, simple, 28, EvOp::FileClose, 0, 0, true);
    operation(73, simple, 28, EvOp::FileFlush, 0, 0, true);
    const Bytes info = layout({{kIrp, 8}, {kObject, 8}, {kKey, 8}, {0x7777, 8}, {55, 4}, {13, 4}});
    operation(69, info, 40, EvOp::FileSetInfo, 13, 0, true);
    operation(70, info, 40, EvOp::FileDelete, 13, 0, true);
    operation(71, info, 40, EvOp::FileRename, 13, 0, true);
    operation(74, info, 40, EvOp::FileQueryInfo, 13, 0, true);
    operation(75, info, 40, EvOp::FileFsControl, 13, 0, true);
    const Bytes directory = layout({{kIrp, 8}, {kObject, 8}, {kKey, 8}, {55, 4}, {4096, 4}, {37, 4}, {2, 4}});
    operation(72, directory, 40, EvOp::FileDirEnum, 37, 0, true);
    operation(77, directory, 40, EvOp::FileDirNotify, 37, 0, true);

    const Bytes end = layout({{kIrp, 8}, {1234, 8}, {0xC0000005, 4}});
    FileEvent f;
    CHECK(whole(decodeFile, 76, 3, end, 20, f) && f.kind == Kind::Completed && f.irp == kIrp && f.transferred == 1234 &&
          f.status == 0xC0000005);
    CHECK(!decodeFile({end.data(), 20, 76, 2}, f) && !decodeFile({transfer.data(), 44, 1, 3}, f) &&
          !decodeFile({transfer.data(), 44, 63, 3}, f) && !decodeFile({transfer.data(), 44, 78, 3}, f));
}

// ---------------------------------------------------------------- what the trace remembers
void testSameProgram() {
    CHECK(sameProgram(L"C:\\a\\tool.exe", L"tool.exe") && sameProgram(L"C:\\a\\TOOL.EXE", L"tool.exe") &&
          sameProgram(L"tool.exe", L"tool.exe") && sameProgram(L"C:/a/tool.exe", L"tool.exe"));
    CHECK(!sameProgram(L"C:\\a\\tool.exe", L"other.exe") && !sameProgram(L"C:\\tool.exe\\b.exe", L"tool.exe") &&
          !sameProgram(L"C:\\a\\tool.exe.bak", L"tool.exe") && !sameProgram(L"C:\\a\\tool.ex", L"tool.exe"));
    // The kernel cuts a long name off, but never a short one.
    CHECK(sameProgram(L"C:\\a\\averylongprogramname.exe", L"averylongprogr") &&
          sameProgram(L"C:\\a\\averylongprogramname.exe", L"averylongprogra"));
    CHECK(!sameProgram(L"C:\\a\\averylongprogramname.exe", L"averylongprog"));
    // From a letter on that is not plain ASCII, nothing can be compared any more; before it, it can.
    CHECK(sameProgram(L"C:\\a\\t\u00E9l\u00E9.exe", L"t?l?.exe") &&
          sameProgram(L"C:\\a\\t\u00E9l\u00E9.exe", L"tele.exe") &&
          sameProgram(L"C:\\a\\t\u00E9l\u00E9.exe", L"t\u00E9l\u00E9.exe"));
    CHECK(!sameProgram(L"C:\\a\\z\u00E9l\u00E9.exe", L"t\u00E9l\u00E9.exe"));
}

void testNames() {
    TraceNames names;
    CHECK(names.intern(L"") == 0 && !names.find(0) && !names.find(1) && !names.use(1));
    const u32 a = names.intern(L"C:\\a"), b = names.intern(L"C:\\b"), c = names.intern(L"C:\\c");
    CHECK(a && b && c && a != b && b != c && a != c && names.intern(L"C:\\a") == a && names.intern(L"C:\\A") != a);
    CHECK(names.find(b) && *names.find(b) == L"C:\\b");
    CHECK(names.isOwnSpool(names.intern(L"C:\\Windows\\System32\\LogFiles\\WMI\\RtBackup\\EtwRTSession.etl")) &&
          !names.isOwnSpool(a) && !names.isOwnSpool(999999));

    // Forgotten oldest first, "old" being what has not been used for longest.
    TraceNames few;
    const u32 one = few.intern(L"one"), two = few.intern(L"two"), three = few.intern(L"three");
    CHECK(few.use(one));
    few.trim(1, 0);
    CHECK(few.find(one) && !few.find(two) && few.find(three) && !few.use(two));
    few.trim(1000, ~0ull);   // everything fits: nothing goes
    CHECK(few.find(one) && few.find(three));
    few.trim(1000, 0);
    CHECK(!few.find(one) && !few.find(three));
    // A number whose text is gone has none; it does not come back with another.
    bool again = false;
    for (int i = 0; i < 5000; ++i) {
        const u32 id = few.intern(format(L"text %d", i));
        again |= id == one || id == two || id == three;
    }
    CHECK(!again && !few.find(one) && !few.find(two) && !few.find(three) && few.intern(L"one") != one);
}

void testAgingTable() {
    AgingTable<u32, int> table(100);
    size_t most = 0;
    bool kept = true;
    table.set(0, -1);
    for (u32 k = 1; k <= 10000; ++k) {
        table.set(k, static_cast<int>(k));
        most = std::max(most, table.size());
        const int* used = table.find(0);
        kept = kept && used && *used == -1;
    }
    expect(most <= 100, L"the table keeps its ceiling", format(L"%zu entries", most));
    expect(kept, L"an entry in use is never let go");
    CHECK(!table.contains(1) && !table.find(1) && table.contains(10000) && *table.find(10000) == 10000);
    table.set(10000, 5);
    CHECK(*table.find(10000) == 5);
    table.erase(10000);
    CHECK(!table.find(10000) && table.contains(0));

    // Entries that count for more than one: the sum has the ceiling, not the number.
    AgingTable<u32, int> heavy(10);
    for (u32 k = 1; k <= 5; ++k)
        heavy.set(k, 0);
    heavy.set(6, 0, 5);
    CHECK(heavy.size() == 6);
    heavy.set(7, 0);
    CHECK(!heavy.contains(1) && !heavy.contains(5) && heavy.contains(6) && heavy.contains(7) && heavy.size() == 2);
    // Overwritten and erased entries no longer count.
    AgingTable<u32, int> same(10);
    for (int i = 0; i < 100; ++i)
        same.set(1, i);
    for (u32 k = 2; k <= 5; ++k)
        same.set(k, 0);
    CHECK(same.size() == 5 && *same.find(1) == 99);
}

void testTracedProcesses() {
    constexpr u64 kSecond = 10'000'000, T = 134'000'000'000'000'000ull;
    TracedProcesses traced;
    const auto nameAt = [&](u32 pid, u64 when) {
        const auto* p = traced.at(pid, when);
        return p ? p->name : std::wstring(L"(nobody)");
    };
    // An id that is used again, after an end that was reported.
    traced.start(100, T, L"first.exe");
    const u32 first = traced.serialOf(100);
    traced.io(100, T + 1 * kSecond).netSent += 5;
    traced.end(100, T + 10 * kSecond);
    CHECK(first && traced.serialOf(100) == 0 && traced.present().empty() && traced.gone().size() == 1);
    traced.start(100, T + 20 * kSecond, L"second.exe");
    CHECK(traced.serialOf(100) && traced.serialOf(100) != first);
    CHECK(traced.io(100, T + 21 * kSecond).netSent == 0);   // nothing is inherited
    CHECK(nameAt(100, T + 5 * kSecond) == L"first.exe" && nameAt(100, T + 25 * kSecond) == L"second.exe" &&
          nameAt(100, T + 15 * kSecond) == L"(nobody)");
    // The time a process gives as its creation is a moment before the event that says so; what it had
    // begun is finished a moment after its end.
    CHECK(nameAt(100, T + 19 * kSecond) == L"second.exe" && nameAt(100, T + 11 * kSecond) == L"first.exe" &&
          nameAt(100, T - 1 * kSecond) == L"first.exe");
    CHECK(nameAt(100, T - 10 * kSecond) == L"(nobody)" && nameAt(4, T) == L"(nobody)");

    // The end of the first was not reported: it is taken to have ended when it was last heard of.
    traced.start(200, T, L"lost.exe");
    traced.io(200, T + 3 * kSecond).diskRead = 7;
    traced.start(200, T + 50 * kSecond, L"next.exe");
    CHECK(traced.io(200, T + 51 * kSecond).diskRead == 0 && nameAt(200, T + 2 * kSecond) == L"lost.exe" &&
          nameAt(200, T + 60 * kSecond) == L"next.exe" && nameAt(200, T + 30 * kSecond) == L"(nobody)");

    // Listed as running and, a moment later, reported as started: one process, not two.
    traced.running(300, T, T + kSecond, L"both.exe");
    const u32 both = traced.serialOf(300);
    traced.start(300, T + kSecond, L"both.exe");
    CHECK(both && traced.serialOf(300) == both);
    // Listed without a time: it was there before the trace.
    traced.running(301, 0, T, L"old.exe");
    CHECK(nameAt(301, T - 1000 * kSecond) == L"old.exe");

    // What a process had set going and is finished right after its end still counts for it.
    traced.start(400, T, L"writer.exe");
    traced.end(400, T + 10 * kSecond);
    traced.io(400, T + 11 * kSecond).diskWritten += 9;
    CHECK(traced.serialOf(400) == 0 && traced.at(400, T + 5 * kSecond) &&
          traced.at(400, T + 5 * kSecond)->io.diskWritten == 9);

    // The program file is among the first images; a library is not taken for it.
    traced.start(500, T, L"tool.exe");
    CHECK(traced.wantsImage(500) && !traced.wantsImage(12345));
    traced.image(500, L"C:\\Windows\\System32\\ntdll.dll");
    CHECK(traced.wantsImage(500) && traced.at(500, T)->image.empty());
    traced.image(500, L"C:\\x\\tool.exe");
    traced.image(500, L"C:\\y\\tool.exe");
    CHECK(!traced.wantsImage(500) && traced.at(500, T)->image == L"C:\\x\\tool.exe");
    traced.start(501, T, L"tool.exe");
    for (int i = 0; i < 100; ++i)
        traced.image(501, format(L"C:\\Windows\\System32\\library%d.dll", i));
    CHECK(!traced.wantsImage(501) && traced.at(501, T)->image.empty());   // it is given up in the end
    // Somebody nobody announced: known from the first thing it did, without a name or a program.
    traced.io(600, T + 5 * kSecond).netRecv = 1;
    CHECK(traced.serialOf(600) && !traced.wantsImage(600) && traced.at(600, T + 6 * kSecond) &&
          traced.at(600, T + 6 * kSecond)->name.empty() && !traced.at(600, T));

    // The ones that have gone are remembered for a while, not for ever.
    for (u32 i = 0; i < 3000; ++i) {
        traced.start(1000 + i, T + i, L"short.exe");
        traced.end(1000 + i, T + i + 1);
    }
    CHECK(traced.gone().size() < 1000 && traced.at(1000 + 2999, T + 2999) && traced.gone().back().pid == 1000 + 2999);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"etwparse_test",
                    {{L"whole", L"events as the kernel writes them", testWholeEvents},
                     {L"damaged", L"events cut short, with lengths that lie, and noise", testDamagedEvents},
                     {L"pieces", L"text and account names inside an event", testPieces},
                     {L"others", L"threads, libraries, network, disk, registry, files", testOtherEvents},
                     {L"life-fields", L"processes, threads and libraries, field by field", testLifeFields},
                     {L"network-fields", L"connections, field by field", testNetworkFields},
                     {L"disk-fields", L"disk and registry events, field by field", testDiskAndRegistryFields},
                     {L"file-fields", L"file events, field by field", testFileFields},
                     {L"same-program", L"a path against the short name the kernel gives", testSameProgram},
                     {L"names", L"texts kept once, and forgotten", testNames},
                     {L"table", L"the table with a ceiling", testAgingTable},
                     {L"processes", L"process ids that are used again", testTracedProcesses}});
}
