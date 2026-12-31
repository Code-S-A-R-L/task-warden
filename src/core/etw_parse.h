// Decoding of the kernel's trace events: from the bytes of an event to a structure with names.
// Shared by the live trace (core/etw.cpp) and the reader of recorded traces (core/tracefile.cpp).
//
// The bytes come from the kernel, but parts of them were written by whoever caused the event, and a
// recorded trace comes through a file: everything read is checked against the size of the payload,
// and an event that does not fit its layout is refused rather than half understood. Nothing here
// keeps any state or asks Windows for anything, so all of it can be run on bytes out of a test.
#pragma once

#include "core/common.h"
#include "core/etw.h"

namespace tw::etwparse {

// The layouts are those of a 64-bit kernel (8-byte pointers), the only kind this program runs on.
// Events that say they come from a 32-bit one are to be left out by whoever reads the trace.
static_assert(sizeof(void*) == 8, "the event layouts here are those of a 64-bit kernel");

// One event, as the decoders take it.
struct Payload {
    const u8* data = nullptr;
    u32 size = 0;
    u8 opcode = 0, version = 0;

    // The structure at the start of the payload. False: the payload is too short for it.
    template <class T>
    bool read(T& out) const {
        if (!data || size < sizeof(T)) return false;
        memcpy(&out, data, sizeof(T));
        return true;
    }
    std::wstring text(u32 offset) const;   // see readWide
};

// The UTF-16 text starting at `offset`, up to its terminator or the end of the payload.
std::wstring readWide(const u8* data, u32 size, u32 offset);
// "S-1-5-21-..." from the bytes of a SID; empty when they are not one.
std::wstring sidText(const u8* data, u32 size);

// Where a classic kernel event comes from.
enum class KernelSource : u8 { None, Process, Thread, Image, File, Disk, Registry, Tcp, Udp };
KernelSource kernelSource(const GUID& provider);

// ---------------------------------------------------------------- processes and threads
// What happened. (The trace also lists what is running when it begins and when it ends.)
enum class LifeOp : u8 { Start = 1, End = 2, RunningAtBegin = 3, RunningAtEnd = 4 };

struct ProcessEvent {
    LifeOp op = LifeOp::Start;
    u32 pid = 0, ppid = 0, session = 0, exitStatus = 0;
    std::wstring sid;         // of the account it runs as, when recorded
    std::wstring imageName;   // the short name (at most 15 characters)
    std::wstring commandLine;
};
bool decodeProcess(const Payload& p, ProcessEvent& out);

struct ThreadEvent {
    LifeOp op = LifeOp::Start;
    u32 pid = 0, tid = 0;
};
bool decodeThread(const Payload& p, ThreadEvent& out);

// Does a full path name the program that a process event calls `shortName`? The kernel shortens
// that name to 14 or 15 characters and turns letters outside the system's code page into others.
bool sameProgram(std::wstring_view path, std::wstring_view shortName);

// ---------------------------------------------------------------- the rest
// `pathOffset`: where the path starts in the payload (see Payload::text); 0 when it carries none.
struct ImageEvent {
    bool load = true;   // false: unloaded
    u32 pid = 0;
    u64 base = 0, size = 0;
    u32 pathOffset = 0;
};
bool decodeImage(const Payload& p, ImageEvent& out);

struct NetworkEvent {
    EvOp op = EvOp::None;
    u32 pid = 0, size = 0;
    bool v6 = false;
    u8 local[16] = {}, remote[16] = {};   // IPv4: the first four bytes
    u16 localPort = 0, remotePort = 0;
};
bool decodeNetwork(bool tcp, const Payload& p, NetworkEvent& out);
std::wstring endpointsText(const NetworkEvent& e);   // "10.0.0.2:50123 -> 1.2.3.4:443", with a real arrow

struct DiskEvent {
    bool read = true;
    u32 disk = 0, size = 0;
    u64 offset = 0, fileObject = 0;
    u64 responseTicks = 0;   // of the performance counter
    u32 tid = 0;             // the thread that asked for it; 0: not recorded
};
bool decodeDisk(const Payload& p, DiskEvent& out);

struct RegistryEvent {
    // Name: `key` stands for the path in this event from now on
    enum class Kind : u8 { Name, NameGone, Operation } kind = Kind::Operation;
    EvOp op = EvOp::None;
    u32 status = 0, index = 0;
    u64 key = 0;   // the kernel's key control block
    u32 pathOffset = 0;
    bool listed = false;   // the name was not just opened but listed, because a session began or ended
};
bool decodeRegistry(const Payload& p, RegistryEvent& out);

struct FileEvent {
    // Completed: the request `irp` has ended
    enum class Kind : u8 { Name, NameGone, Completed, Operation } kind = Kind::Operation;
    EvOp op = EvOp::None;
    u64 irp = 0;      // the request; 0: none
    u64 object = 0;   // the open file it is about
    u64 key = 0;      // the file behind that (the same for everyone who has it open)
    u32 tid = 0;
    u32 pathOffset = 0;
    u64 a = 0, b = 0;      // see EventTracer::detail
    bool closes = false;   // `object` stands for nothing any more after this
    bool listed = false;   // (Name) the file was open already; it is listed because a session ended
    u32 status = 0;        // (Completed) the NTSTATUS
    u64 transferred = 0;   // (Completed) bytes, for a read or a write
};
bool decodeFile(const Payload& p, FileEvent& out);

}   // namespace tw::etwparse
