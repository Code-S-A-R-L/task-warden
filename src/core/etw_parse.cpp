#include "core/etw_parse.h"

namespace tw::etwparse {

namespace {

// ================================================================ the layouts
// The fixed part of each payload, as the kernel's MOF classes (wmicore.mof; the name is given with
// each) describe it for 64-bit systems. What follows it - text, a SID - starts right behind.
#pragma pack(push, 1)

struct ProcessPayload {   // Process_V3_TypeGroup1; version 4 puts a u32 of flags behind it
    u64 uniqueProcessKey;
    u32 processId;
    u32 parentId;
    u32 sessionId;
    u32 exitStatus;
    u64 directoryTableBase;
    // UserSID, ImageFileName (ANSI), CommandLine (UTF-16)
};
static_assert(sizeof(ProcessPayload) == 32);

struct ThreadPayload {   // Thread_V2_TypeGroup1 and later
    u32 processId;
    u32 threadId;
};
static_assert(sizeof(ThreadPayload) == 8);

struct ImagePayload {   // Image_Load
    u64 imageBase;
    u64 imageSize;
    u32 processId;
    u32 checkSum;
    u32 timeDateStamp;
    u32 reserved0;
    u64 defaultBase;
    u32 reserved1[4];
    // FileName
};
static_assert(sizeof(ImagePayload) == 56);

struct IpHead {   // TcpIp_TypeGroup1, UdpIp_TypeGroup1 (and _TypeGroup3 for IPv6)
    u32 processId;
    u32 size;
};
struct Ip4Payload {
    IpHead head;
    u8 remote[4];
    u8 local[4];
    u8 remotePort[2];   // in network order
    u8 localPort[2];
};
static_assert(sizeof(Ip4Payload) == 20);
struct Ip6Payload {
    IpHead head;
    u8 remote[16];
    u8 local[16];
    u8 remotePort[2];
    u8 localPort[2];
};
static_assert(sizeof(Ip6Payload) == 44);

struct DiskPayload {   // DiskIo_TypeGroup1
    u32 diskNumber;
    u32 irpFlags;
    u32 transferSize;
    u32 reserved;
    u64 byteOffset;
    u64 fileObject;
    u64 irp;
    u64 highResResponseTime;
    // version 3: u32 IssuingThreadId
};
static_assert(sizeof(DiskPayload) == 48);

struct RegistryPayload {   // Registry_TypeGroup1
    u64 initialTime;
    u32 status;
    u32 index;
    u64 keyHandle;
    // KeyName
};
static_assert(sizeof(RegistryPayload) == 24);

struct FileNamePayload {   // FileIo_Name
    u64 fileObject;
    // FileName
};
static_assert(sizeof(FileNamePayload) == 8);

struct FileCreatePayload {   // FileIo_Create (version 3, as all of the following)
    u64 irp;
    u64 fileObject;
    u32 threadId;
    u32 createOptions;
    u32 fileAttributes;
    u32 shareAccess;
    // OpenPath
};
static_assert(sizeof(FileCreatePayload) == 32);

struct FileReadWritePayload {   // FileIo_ReadWrite
    u64 offset;
    u64 irp;
    u64 fileObject;
    u64 fileKey;
    u32 threadId;
    u32 ioSize;
    u32 ioFlags;
};
static_assert(sizeof(FileReadWritePayload) == 44);

struct FileSimplePayload {   // FileIo_SimpleOp
    u64 irp;
    u64 fileObject;
    u64 fileKey;
    u32 threadId;
};
static_assert(sizeof(FileSimplePayload) == 28);

struct FileInfoPayload {   // FileIo_Info
    u64 irp;
    u64 fileObject;
    u64 fileKey;
    u64 extraInfo;
    u32 threadId;
    u32 infoClass;
};
static_assert(sizeof(FileInfoPayload) == 40);

struct FileDirectoryPayload {   // FileIo_DirEnum
    u64 irp;
    u64 fileObject;
    u64 fileKey;
    u32 threadId;
    u32 length;
    u32 infoClass;
    u32 fileIndex;
    // FileName: the pattern that was asked for
};
static_assert(sizeof(FileDirectoryPayload) == 40);

struct FileEndPayload {   // FileIo_OpEnd
    u64 irp;
    u64 extraInfo;
    u32 ntStatus;
};
static_assert(sizeof(FileEndPayload) == 20);

#pragma pack(pop)

// The oldest versions of the events whose layout is the one above.
constexpr u8 kProcessVersion = 3, kProcessVersionWithFlags = 4, kThreadVersion = 2, kFileVersion = 3;

// ================================================================ the opcodes
enum : u8 { ImageUnload = 2, ImageLoad = 10 };

// An IPv6 event's opcode is the IPv4 one plus this.
constexpr u8 kIpV6Opcodes = 16;
enum : u8 {
    IpSend = 10,
    IpReceive = 11,
    IpConnect = 12,
    IpDisconnect = 13,
    IpRetransmit = 14,
    IpAccept = 15,
    IpReconnect = 16
};

enum : u8 { DiskReadDone = 10, DiskWriteDone = 11 };

enum : u8 {
    KeyCreate = 10,
    KeyOpen = 11,
    KeyDelete = 12,
    KeyQuery = 13,
    KeySetValue = 14,
    KeyDeleteValue = 15,
    KeyQueryValue = 16,
    KeyEnumerate = 17,
    KeyEnumerateValues = 18,
    KeyQueryMultiple = 19,
    KeySetInformation = 20,
    KeyFlush = 21,
    KeyNameKnown = 22,
    KeyNameGone = 23,
    KeyNameListedAtBegin = 24,
    KeyNameListedAtEnd = 25,
    KeyClose = 27
};

enum : u8 {
    FileNameKnown = 0,
    FileNameCreate = 32,
    FileNameDelete = 35,
    FileNameListed = 36,
    FileCreate = 64,
    FileCleanup = 65,
    FileClose = 66,
    FileRead = 67,
    FileWrite = 68,
    FileSetInfo = 69,
    FileDelete = 70,
    FileRename = 71,
    FileDirEnum = 72,
    FileFlush = 73,
    FileQueryInfo = 74,
    FileFsControl = 75,
    FileOperationEnd = 76,
    FileDirNotify = 77
};

// ================================================================ helpers
u32 rd32(const u8* p) {
    u32 v;
    memcpy(&v, p, sizeof(v));
    return v;
}

u16 networkOrder(const u8 (&p)[2]) {
    return (u16)((p[0] << 8) | p[1]);
}

std::wstring ipv4Text(const u8* p) {
    return format(L"%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
}

std::wstring ipv6Text(const u8* p) {
    // Compact form: collapse the longest run of zero groups.
    u16 g[8];
    for (int i = 0; i < 8; ++i)
        g[i] = (u16)((p[i * 2] << 8) | p[i * 2 + 1]);
    int best = -1, bestLen = 0;
    for (int i = 0; i < 8;) {
        if (g[i] != 0) {
            ++i;
            continue;
        }
        int j = i;
        while (j < 8 && g[j] == 0)
            ++j;
        if (j - i > bestLen) {
            best = i;
            bestLen = j - i;
        }
        i = j;
    }
    std::wstring s;
    for (int i = 0; i < 8; ++i) {
        if (bestLen >= 2 && i == best) {
            s += L"::";
            i += bestLen - 1;
            continue;
        }
        if (!s.empty() && s.back() != L':') s += L':';
        s += format(L"%x", g[i]);
    }
    return s;
}

}   // namespace

// ================================================================ text
std::wstring readWide(const u8* data, u32 size, u32 offset) {
    if (!data || offset >= size) return {};
    const u8* text = data + offset;
    const u32 most = (size - offset) / sizeof(wchar_t);
    u32 length = 0;
    while (length < most && (text[length * 2] | text[length * 2 + 1]))
        ++length;
    std::wstring out(length, L'\0');
    memcpy(out.data(), text, length * sizeof(wchar_t));
    return out;
}

std::wstring Payload::text(u32 offset) const {
    return readWide(data, size, offset);
}

std::wstring sidText(const u8* data, u32 size) {
    // revision, count, six bytes of authority; then a u32 for each part
    constexpr u32 kFixed = 8, kMostParts = SID_MAX_SUB_AUTHORITIES;
    if (!data || size < kFixed) return {};
    const u32 revision = data[0], parts = data[1];
    if (revision != SID_REVISION || parts > kMostParts || size < kFixed + 4 * parts) return {};
    u64 authority = 0;
    for (u32 i = 2; i < kFixed; ++i)
        authority = (authority << 8) | data[i];
    std::wstring s = format(L"S-%u-%llu", revision, authority);
    for (u32 i = 0; i < parts; ++i)
        s += format(L"-%u", rd32(data + kFixed + 4 * i));
    return s;
}

// ================================================================ sources
KernelSource kernelSource(const GUID& provider) {
    // The GUIDs of the classic kernel event classes (evntrace.h describes them in comments only).
    static constexpr struct {
        GUID guid;
        KernelSource source;
    } known[] = {
        {{0x90cbdc39, 0x4a3e, 0x11d1, {0x84, 0xf4, 0x00, 0x00, 0xf8, 0x04, 0x64, 0xe3}}, KernelSource::File},
        {{0x3d6fa8d4, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}}, KernelSource::Disk},
        {{0x3d6fa8d1, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}}, KernelSource::Thread},
        {{0xae53722e, 0xc863, 0x11d2, {0x86, 0x59, 0x00, 0xc0, 0x4f, 0xa3, 0x21, 0xa1}}, KernelSource::Registry},
        {{0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0x00, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}}, KernelSource::Tcp},
        {{0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}}, KernelSource::Udp},
        {{0x2cb15d1d, 0x5fc1, 0x11d2, {0xab, 0xe1, 0x00, 0xa0, 0xc9, 0x11, 0xf5, 0x18}}, KernelSource::Image},
        {{0x3d6fa8d0, 0xfe05, 0x11d0, {0x9d, 0xda, 0x00, 0xc0, 0x4f, 0xd7, 0xba, 0x7c}}, KernelSource::Process},
    };
    for (const auto& k : known)
        if (IsEqualGUID(k.guid, provider)) return k.source;
    return KernelSource::None;
}

// ================================================================ processes and threads
bool decodeProcess(const Payload& p, ProcessEvent& out) {
    if (p.opcode < (u8)LifeOp::Start || p.opcode > (u8)LifeOp::RunningAtEnd || p.version < kProcessVersion)
        return false;
    ProcessPayload head;
    if (!p.read(head)) return false;
    ProcessEvent e;
    e.op = (LifeOp)p.opcode;
    e.pid = head.processId;
    e.ppid = head.parentId;
    e.session = head.sessionId;
    e.exitStatus = head.exitStatus;

    // The account: a TOKEN_USER (a pointer that means nothing here, four bytes of attributes, four
    // of padding) and the SID behind it - or four bytes of zero when none was recorded.
    constexpr u32 kTokenUser = 16, kNoSid = 4;
    u32 at = sizeof(head) + (p.version >= kProcessVersionWithFlags ? sizeof(u32) : 0u);
    if (at + kNoSid > p.size) return false;
    if (rd32(p.data + at) == 0) {
        at += kNoSid;
    } else {
        at += kTokenUser;
        if (at >= p.size) return false;
        e.sid = sidText(p.data + at, p.size - at);
        // not a SID: this is some other layout, and what follows would be read from the wrong place
        if (e.sid.empty()) return false;
        at += 8 + 4u * p.data[at + 1];
    }

    // The program's short name in the system's code page, then the command line.
    constexpr u32 kLongestName = MAX_PATH;
    u32 end = at;
    while (end < p.size && p.data[end])
        ++end;
    if (end - at > kLongestName) return false;
    e.imageName = widenAnsi(std::string_view(reinterpret_cast<const char*>(p.data + at), end - at));
    e.commandLine = p.text(end + 1);
    out = std::move(e);
    return true;
}

bool decodeThread(const Payload& p, ThreadEvent& out) {
    if (p.opcode < (u8)LifeOp::Start || p.opcode > (u8)LifeOp::RunningAtEnd || p.version < kThreadVersion) return false;
    ThreadPayload d;
    if (!p.read(d)) return false;
    out = ThreadEvent{(LifeOp)p.opcode, d.processId, d.threadId};
    return true;
}

bool sameProgram(std::wstring_view path, std::wstring_view shortName) {
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring_view file = slash == std::wstring_view::npos ? path : path.substr(slash + 1);
    for (size_t i = 0; i < shortName.size(); ++i) {
        const wchar_t ch = shortName[i];
        // From the first letter on that is not plain ASCII, the two cannot be compared: one of them
        // may have been through a code page that does not have it.
        if (ch > 127 || ch == L'?') return true;
        if (i >= file.size()) return false;
        if (file[i] > 127) return true;
        if (towlower(file[i]) != towlower(ch)) return false;
    }
    constexpr size_t kCutAt = 14;   // a name this long may have been cut short
    return shortName.size() >= kCutAt || shortName.size() == file.size();
}

// ================================================================ images
bool decodeImage(const Payload& p, ImageEvent& out) {
    if (p.opcode != ImageLoad && p.opcode != ImageUnload) return false;
    ImagePayload d;
    if (!p.read(d)) return false;
    out.load = p.opcode == ImageLoad;
    out.pid = d.processId;
    out.base = d.imageBase;
    out.size = d.imageSize;
    out.pathOffset = sizeof(d);
    return true;
}

// ================================================================ network
bool decodeNetwork(bool tcp, const Payload& p, NetworkEvent& out) {
    const bool v6 = p.opcode >= IpSend + kIpV6Opcodes;
    const u8 op = v6 ? (u8)(p.opcode - kIpV6Opcodes) : p.opcode;
    EvOp what = EvOp::None;
    if (tcp) {
        switch (op) {
            case IpSend: what = EvOp::TcpSend; break;
            case IpReceive: what = EvOp::TcpReceive; break;
            case IpConnect: what = EvOp::TcpConnect; break;
            case IpDisconnect: what = EvOp::TcpDisconnect; break;
            case IpRetransmit: what = EvOp::TcpRetransmit; break;
            case IpAccept: what = EvOp::TcpAccept; break;
            case IpReconnect: what = EvOp::TcpReconnect; break;
            default: return false;
        }
    } else {
        if (op == IpSend)
            what = EvOp::UdpSend;
        else if (op == IpReceive)
            what = EvOp::UdpReceive;
        else
            return false;
    }
    IpHead head;
    if (v6) {
        Ip6Payload d;
        if (!p.read(d)) return false;
        head = d.head;
        memcpy(out.remote, d.remote, sizeof(d.remote));
        memcpy(out.local, d.local, sizeof(d.local));
        out.remotePort = networkOrder(d.remotePort);
        out.localPort = networkOrder(d.localPort);
    } else {
        Ip4Payload d;
        if (!p.read(d)) return false;
        head = d.head;
        memcpy(out.remote, d.remote, sizeof(d.remote));
        memcpy(out.local, d.local, sizeof(d.local));
        out.remotePort = networkOrder(d.remotePort);
        out.localPort = networkOrder(d.localPort);
    }
    out.op = what;
    out.v6 = v6;
    out.pid = head.processId;
    out.size = head.size;
    return true;
}

std::wstring endpointsText(const NetworkEvent& e) {
    const auto address = [&](const u8* p) {
        return e.v6 ? L"[" + ipv6Text(p) + L"]" : ipv4Text(p);
    };
    return format(L"%s:%u \u2192 %s:%u", address(e.local).c_str(), e.localPort, address(e.remote).c_str(),
                  e.remotePort);
}

// ================================================================ disk
bool decodeDisk(const Payload& p, DiskEvent& out) {
    if (p.opcode != DiskReadDone && p.opcode != DiskWriteDone) return false;
    DiskPayload d;
    if (!p.read(d)) return false;
    out.read = p.opcode == DiskReadDone;
    out.disk = d.diskNumber;
    out.size = d.transferSize;
    out.offset = d.byteOffset;
    out.fileObject = d.fileObject;
    out.responseTicks = d.highResResponseTime;
    out.tid = p.size >= sizeof(d) + sizeof(u32) ? rd32(p.data + sizeof(d)) : 0;
    return true;
}

// ================================================================ registry
bool decodeRegistry(const Payload& p, RegistryEvent& out) {
    RegistryPayload d;
    if (!p.read(d)) return false;
    using Kind = RegistryEvent::Kind;
    Kind kind = Kind::Operation;
    EvOp op = EvOp::None;
    switch (p.opcode) {
        case KeyNameKnown:
        case KeyNameListedAtBegin:
        case KeyNameListedAtEnd: kind = Kind::Name; break;
        case KeyNameGone: kind = Kind::NameGone; break;
        case KeyCreate: op = EvOp::RegCreateKey; break;
        case KeyOpen: op = EvOp::RegOpenKey; break;
        case KeyDelete: op = EvOp::RegDeleteKey; break;
        case KeyQuery: op = EvOp::RegQueryKey; break;
        case KeySetValue: op = EvOp::RegSetValue; break;
        case KeyDeleteValue: op = EvOp::RegDeleteValue; break;
        case KeyQueryValue: op = EvOp::RegQueryValue; break;
        case KeyEnumerate: op = EvOp::RegEnumKey; break;
        case KeyEnumerateValues: op = EvOp::RegEnumValue; break;
        case KeyQueryMultiple: op = EvOp::RegQueryMultipleValue; break;
        case KeySetInformation: op = EvOp::RegSetInfo; break;
        case KeyFlush: op = EvOp::RegFlush; break;
        case KeyClose: op = EvOp::RegCloseKey; break;
        default: return false;
    }
    out.kind = kind;
    out.op = op;
    out.status = d.status;
    out.index = d.index;
    out.key = d.keyHandle;
    out.pathOffset = sizeof(d);
    out.listed = p.opcode == KeyNameListedAtBegin || p.opcode == KeyNameListedAtEnd;
    return true;
}

// ================================================================ files
namespace {

bool decodeFileName(const Payload& p, FileEvent& out) {
    FileNamePayload d;
    if (!p.read(d)) return false;
    out.kind = p.opcode == FileNameDelete ? FileEvent::Kind::NameGone : FileEvent::Kind::Name;
    out.object = d.fileObject;
    out.pathOffset = out.kind == FileEvent::Kind::Name ? sizeof(d) : 0;
    out.listed = p.opcode == FileNameListed;
    return true;
}

bool decodeFileCreate(const Payload& p, FileEvent& out) {
    FileCreatePayload d;
    if (!p.read(d)) return false;
    out.op = EvOp::FileCreate;
    out.irp = d.irp;
    out.object = d.fileObject;
    out.tid = d.threadId;
    out.a = d.createOptions;   // the disposition in the top byte
    out.b = (u64)d.fileAttributes | ((u64)d.shareAccess << 32);
    out.pathOffset = sizeof(d);
    return true;
}

bool decodeFileReadWrite(const Payload& p, FileEvent& out) {
    FileReadWritePayload d;
    if (!p.read(d)) return false;
    out.op = p.opcode == FileRead ? EvOp::FileRead : EvOp::FileWrite;
    out.irp = d.irp;
    out.object = d.fileObject;
    out.key = d.fileKey;
    out.tid = d.threadId;
    out.a = d.offset;
    out.b = d.ioSize;   // as asked for; how much it was comes with the end of the request
    return true;
}

bool decodeFileSimple(const Payload& p, FileEvent& out) {
    FileSimplePayload d;
    if (!p.read(d)) return false;
    out.op = p.opcode == FileCleanup ? EvOp::FileCleanup : p.opcode == FileClose ? EvOp::FileClose : EvOp::FileFlush;
    out.irp = d.irp;
    out.object = d.fileObject;
    out.key = d.fileKey;
    out.tid = d.threadId;
    out.closes = p.opcode == FileClose;
    return true;
}

bool decodeFileInfo(const Payload& p, FileEvent& out) {
    FileInfoPayload d;
    if (!p.read(d)) return false;
    switch (p.opcode) {
        case FileSetInfo: out.op = EvOp::FileSetInfo; break;
        case FileDelete: out.op = EvOp::FileDelete; break;
        case FileRename: out.op = EvOp::FileRename; break;
        case FileQueryInfo: out.op = EvOp::FileQueryInfo; break;
        default: out.op = EvOp::FileFsControl; break;
    }
    out.irp = d.irp;
    out.object = d.fileObject;
    out.key = d.fileKey;
    out.tid = d.threadId;
    out.a = d.infoClass;   // the control code, for FileFsControl
    return true;
}

bool decodeFileDirectory(const Payload& p, FileEvent& out) {
    FileDirectoryPayload d;
    if (!p.read(d)) return false;
    out.op = p.opcode == FileDirEnum ? EvOp::FileDirEnum : EvOp::FileDirNotify;
    out.irp = d.irp;
    out.object = d.fileObject;
    out.key = d.fileKey;
    out.tid = d.threadId;
    out.a = d.infoClass;
    return true;
}

bool decodeFileEnd(const Payload& p, FileEvent& out) {
    FileEndPayload d;
    if (!p.read(d)) return false;
    out.kind = FileEvent::Kind::Completed;
    out.irp = d.irp;
    out.status = d.ntStatus;
    out.transferred = d.extraInfo;
    return true;
}

}   // namespace

bool decodeFile(const Payload& p, FileEvent& out) {
    out = FileEvent{};
    switch (p.opcode) {   // the name events also come with the disk events, and have one layout only
        case FileNameKnown:
        case FileNameCreate:
        case FileNameDelete:
        case FileNameListed: return decodeFileName(p, out);
        default: break;
    }
    if (p.version < kFileVersion) return false;
    switch (p.opcode) {
        case FileCreate: return decodeFileCreate(p, out);
        case FileRead:
        case FileWrite: return decodeFileReadWrite(p, out);
        case FileCleanup:
        case FileClose:
        case FileFlush: return decodeFileSimple(p, out);
        case FileSetInfo:
        case FileDelete:
        case FileRename:
        case FileQueryInfo:
        case FileFsControl: return decodeFileInfo(p, out);
        case FileDirEnum:
        case FileDirNotify: return decodeFileDirectory(p, out);
        case FileOperationEnd: return decodeFileEnd(p, out);
        default: return false;
    }
}

}   // namespace tw::etwparse
