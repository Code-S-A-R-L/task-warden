// core/etw_parse and core/tracefile_events: the payloads of the kernel's trace events, live and out of a
// recorded file. An input is a row of events, each with four bytes in front: where it comes from, its
// opcode (or number), its version, and the length of the payload that follows.
#include "fuzz.h"

#include "core/etw_parse.h"
#include "core/tracefile_events.h"

#include <tdh.h>

using namespace fuzz;
using namespace tw::etwparse;

namespace {

// The providers whose events are decoded, as they are named in an event (evntrace.h, by their MOF classes).
constexpr GUID kProcess = {0x3d6fa8d0, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}};

// The layout of the provider's events as Windows has it, written out: a test does not depend on the
// Windows it runs on.
bool layoutOf(EVENT_RECORD& event, std::vector<tracefile::LayoutItem>& items) {
    using tracefile::Field;
    items = {{TDH_INTYPE_UINT32, Field::ProcessId},
             {TDH_INTYPE_FILETIME, Field::CreateTime},
             {TDH_INTYPE_UINT32, Field::ParentId},
             {TDH_INTYPE_UINT32, Field::SessionId}};
    if (event.EventHeader.EventDescriptor.Version % 2) items.push_back({TDH_INTYPE_SID, Field::Other});
    items.push_back({TDH_INTYPE_ANSISTRING, Field::Other});
    items.push_back({TDH_INTYPE_UNICODESTRING, Field::ImageName});
    items.push_back({TDH_INTYPE_BINARY, Field::Other});
    return event.EventHeader.EventDescriptor.Version < 200;
}

void textAt(const Payload& p, u32 offset) {
    require(p.text(offset).size() * sizeof(wchar_t) <= p.size, "a text longer than the event");
}

void decodeEach(const Payload& p) {
    if (ProcessEvent e; decodeProcess(p, e)) {
        require(e.commandLine.size() * sizeof(wchar_t) <= p.size && e.imageName.size() <= p.size,
                "a process event with more text than it has room for");
        (void)sameProgram(e.commandLine, e.imageName);
    }
    ThreadEvent thread;
    decodeThread(p, thread);
    if (ImageEvent e; decodeImage(p, e) && e.pathOffset) textAt(p, e.pathOffset);
    for (const bool tcp : {true, false})
        if (NetworkEvent e; decodeNetwork(tcp, p, e))
            require(!endpointsText(e).empty(), "a connection between nothing");
    DiskEvent disk;
    decodeDisk(p, disk);
    if (RegistryEvent e; decodeRegistry(p, e) && e.pathOffset) textAt(p, e.pathOffset);
    if (FileEvent e; decodeFile(p, e) && e.pathOffset) textAt(p, e.pathOffset);
    textAt(p, p.opcode);
    if (p.data) (void)sidText(p.data, p.size);
}

void append(Bytes& b, u8 source, u8 opcode, u8 version, const Bytes& payload) {
    for (const size_t v : {size_t(source), size_t(opcode), size_t(version), payload.size()})
        b.push_back(static_cast<u8>(v));
    b.insert(b.end(), payload.begin(), payload.end());
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using namespace samples;
    const Bytes process = processEvent(4, true, "tool.exe", L"tool.exe --flag"),
                older = processEvent(3, false, "tool.exe", L"tool.exe");
    std::vector<Seed> out;
    const auto one = [&](const char* name, u8 source, u8 opcode, u8 version, const Bytes& payload) {
        Bytes b;
        append(b, source, opcode, version, payload);
        out.push_back({name, b});
    };
    one("process", 0, 1, 4, process);
    one("process-v3", 0, 1, 3, older);
    one("process-cut", 0, 1, 4, Bytes(process.begin(), process.begin() + 60));
    Bytes account = process;
    account[36 + 16 + 1] = 200;
    one("process-long-account", 0, 1, 4, account);
    one("thread", 0, 1, 2, layout({{4242, 4}, {77, 4}}));
    Bytes image = layout(
        {{0x7FF611110000, 8}, {0x22000, 8}, {4242, 4}, {0, 4}, {0, 4}, {0, 4}, {0x7FF666660000, 8}, {0, 8}, {0, 8}});
    putWide(image, L"\\Device\\HarddiskVolume3\\x\\tool.exe");
    one("image", 0, 10, 2, image);
    one("tcp", 0, 10, 2, layout({{4242, 4}, {1500, 4}, {0x04030201, 4}, {0x0200000A, 4}, {0xCBC3BB01, 4}}));
    one("tcp-6", 0, 26, 2,
        layout({{4242, 4}, {1500, 4}, {0xB80D0120, 8}, {1, 8}, {0x80FE, 8}, {2, 8}, {0xCBC3BB01, 4}}));
    one("disk", 0, 10, 3,
        layout({{3, 4}, {0x10, 4}, {4096, 4}, {0, 4}, {0x123456789A, 8}, {1, 8}, {2, 8}, {777, 8}, {55, 4}}));
    Bytes key = layout({{1, 8}, {0, 4}, {5, 4}, {0xFFFFA001, 8}});
    putWide(key, L"Software\\Example");
    one("registry", 0, 11, 2, key);
    Bytes create = layout({{1, 8}, {2, 8}, {55, 4}, {0x05000060, 4}, {0x80, 4}, {7, 4}});
    putWide(create, L"\\??\\C:\\a.txt");
    one("file-create", 0, 64, 3, create);
    one("file-read", 0, 67, 3, layout({{0, 8}, {1, 8}, {2, 8}, {3, 8}, {55, 4}, {4096, 4}, {9, 4}}));
    one("file-end", 0, 76, 3, layout({{1, 8}, {1234, 8}, {0xC0000005, 4}}));
    // A recorded trace: the same process reported by the kernel and by the provider, and its end.
    Bytes provider = layout({{4242, 4}, {134'114'112'000'000'000, 8}, {17, 4}, {1, 4}});
    provider.push_back(0);
    putWide(provider, L"\\Device\\HarddiskVolume3\\x\\tool.exe");
    Bytes trace;
    append(trace, 1, 1, 4, process);
    append(trace, 2, 1, 2, provider);
    append(trace, 1, 2, 4, process);
    append(trace, 2, 2, 2, provider);
    append(trace, 2, 15, 3, provider);
    append(trace, 2, 1, 255, provider);
    out.push_back({"trace", trace});
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    tracefile::LifeReader reader(layoutOf);
    Input in(data, size);
    size_t events = 0;
    while (in.size() > 4) {
        const u8 source = in.take<u8>(), opcode = in.take<u8>(), version = in.take<u8>(), length = in.take<u8>();
        // (In memory of exactly its size, so that a read past the end is a read past the end.)
        const Bytes bytes = in.take(static_cast<size_t>(length));
        const std::unique_ptr<u8[]> payload(new u8[bytes.size() + (bytes.empty() ? 1 : 0)]);
        if (!bytes.empty()) memcpy(payload.get(), bytes.data(), bytes.size());
        const Payload p{payload.get(), static_cast<u32>(bytes.size()), opcode, version};
        decodeEach(p);
        EVENT_RECORD record{};
        record.EventHeader.ProviderId = source % 2 ? kProcess : kKernelProcessProvider;
        record.EventHeader.Flags = source & 0x80 ? EVENT_HEADER_FLAG_32_BIT_HEADER : EVENT_HEADER_FLAG_64_BIT_HEADER;
        record.EventHeader.TimeStamp.QuadPart = 134'114'112'000'000'000 + static_cast<LONGLONG>(source) * 10'000;
        record.EventHeader.EventDescriptor.Id = opcode;
        record.EventHeader.EventDescriptor.Opcode = opcode;
        record.EventHeader.EventDescriptor.Version = version;
        record.UserData = payload.get();
        record.UserDataLength = static_cast<USHORT>(bytes.size());
        reader.onEvent(record);
        ++events;
    }
    std::vector<ProcLife> lives;
    (void)reader.finish(size % 2 ? ERROR_SUCCESS : ERROR_FILE_CORRUPT, {}, lives);
    require(lives.size() <= events, "more starts and ends than events");
    for (size_t i = 0; i < lives.size(); ++i)
        require(lives[i].pid && (!i || lives[i - 1].time <= lives[i].time), "a record of no process, or out of order");
    return 0;
}
