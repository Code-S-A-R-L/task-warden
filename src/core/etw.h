// Kernel event tracing (ETW): file, registry, network, process, image and disk activity in real time.
// This is the engine behind the Events page (Process Monitor replacement) and the source of
// per-process network / disk attribution. Starting a kernel session requires administrator rights.
#pragma once

#include "core/common.h"
#include "core/etw_io.h"

namespace tw {

enum class EvClass : u8 { Process, Image, File, Registry, Network, Disk, Count };

enum class EvOp : u16 {
    None,
    ProcessStart,
    ProcessExit,
    ImageLoad,
    ImageUnload,
    FileCreate,
    FileRead,
    FileWrite,
    FileClose,
    FileCleanup,
    FileFlush,
    FileSetInfo,
    FileDelete,
    FileRename,
    FileQueryInfo,
    FileFsControl,
    FileDirEnum,
    FileDirNotify,
    RegCreateKey,
    RegOpenKey,
    RegDeleteKey,
    RegQueryKey,
    RegSetValue,
    RegDeleteValue,
    RegQueryValue,
    RegEnumKey,
    RegEnumValue,
    RegQueryMultipleValue,
    RegSetInfo,
    RegFlush,
    RegCloseKey,
    TcpConnect,
    TcpAccept,
    TcpSend,
    TcpReceive,
    TcpDisconnect,
    TcpRetransmit,
    TcpReconnect,
    UdpSend,
    UdpReceive,
    DiskRead,
    DiskWrite,
    Count
};

constexpr u32 kStatusUnknown = 0xFFFFFFFFu;

struct TraceEvent {
    u64 time = 0;   // FILETIME (UTC) when the operation started
    u32 pid = 0, tid = 0;
    EvOp op = EvOp::None;
    EvClass cls = EvClass::Process;
    u32 status = kStatusUnknown;   // NTSTATUS result, kStatusUnknown when not reported
    // text id (EventTracer::text): file path, registry key\value, "local -> remote", image path,
    // command line
    u32 path = 0;
    u64 a = 0, b = 0;     // operation-specific numbers (see EventTracer::detail)
    u32 durationUs = 0;   // elapsed time when known
};

// A process starting or ending, as the kernel reports it at that moment. Not polled: a process
// that lives for a few milliseconds between two samples is reported like any other.
struct ProcLife {
    enum class What : u8 { Start, End, Running };   // Running: it existed already when the trace began
    What what = What::Start;
    u64 time = 0;   // FILETIME (UTC)
    u32 pid = 0;
    u32 ppid = 0;         // the parent Windows recorded for it
    u32 creatorPid = 0;   // the process whose thread made the call. Normally the parent; it differs when
                          // the parent was assigned (elevation, a broker starting it for
                          // someone else). 0: not known
    u32 session = 0;
    u32 exitCode = 0;         // End only
    std::wstring imageName;   // the short name the kernel logs (at most 15 characters)
    std::wstring imagePath;   // the full path of the program file, when the event carries it (recorded traces)
    std::wstring commandLine;
    std::wstring userSid;   // "S-1-5-..." or empty
};

// What the trace has added up for one process.
struct TracedProcess {
    u32 pid = 0;
    // FILETIME (UTC): when it was created; for one that started while the trace ran, the time of the
    // event that said so, a moment later (see sameStart). 0: it was there before, and since when is not known.
    u64 started = 0;
    bool ended = false;
    // the short name the kernel logs; empty when neither its start nor its listing was seen
    std::wstring name;
    TraceIo io;
};

// The live kernel trace. Any number of copies of this program can have one running at a time: each
// has a session of its own (see core/etw_session.h).
//
// Every function may be called from any thread. start(), stop(), close() and setCapture() can take
// a moment (seconds, on a busy machine) and are for background threads; the others never wait
// for them, nor for Windows.
class EventTracer {
public:
    static constexpr u32 CProcess = 1u << (u32)EvClass::Process;
    static constexpr u32 CImage = 1u << (u32)EvClass::Image;
    static constexpr u32 CFile = 1u << (u32)EvClass::File;
    static constexpr u32 CRegistry = 1u << (u32)EvClass::Registry;
    static constexpr u32 CNetwork = 1u << (u32)EvClass::Network;
    static constexpr u32 CDisk = 1u << (u32)EvClass::Disk;
    static constexpr u32 CAll = (1u << (u32)EvClass::Count) - 1;

    EventTracer();
    ~EventTracer();
    EventTracer(const EventTracer&) = delete;
    EventTracer& operator=(const EventTracer&) = delete;

    // Starts the kernel session and the thread that reads it. Per-process network and disk
    // accounting begins immediately; events are only queued for classes selected with setCapture().
    // Totals, counters and what is known about processes begin anew with each start.
    bool start(std::wstring& error);
    void stop();
    void close();   // stop(), and every later start() is refused: for the end of the program
    // Whether the trace is running. The session can also end without stop() - any administrator's
    // tool can stop it - and this then turns false, and start() starts another.
    bool running() const;
    // Why the trace ended by itself - or, while it runs, why start() could not have everything
    // recorded that setCapture() had asked for. Empty when nothing is wrong, and after stop().
    std::wstring lastError() const;

    // Which event classes are queued for drain(). 0 stops queuing (accounting continues). What the
    // kernel is asked for follows from this: file and registry events, and the names of files, are
    // costly and only switched on while a class here needs them. Kept for the next start() when the
    // trace is not running. Returns an error message when the kernel refused, or nothing; the
    // classes that need what it refused are then not captured.
    std::wstring setCapture(u32 classMask);
    u32 capture() const;   // what setCapture() was last asked for

    // Moves all queued events into `out` (appended). Returns the number moved. There is one queue, for
    // one consumer: a second caller would take the first one's events. (In the window that is the Events
    // page, in `tw` the trace command.)
    size_t drain(std::vector<TraceEvent>& out);

    // Every distinct path, registry key and connection an event names is kept once, and events refer
    // to it by number. Whoever drains events and keeps them takes the texts along right away: the
    // tracer forgets the ones not used for longest when they take more memory than the state of the
    // machine allows (see budget()), and all of them a while after the last capture has ended. A
    // number whose text has been forgotten has none; it never stands for another one.
    std::wstring text(u32 id) const;

    // The process that had this id at that moment, also after it has ended (the last few hundred
    // are remembered). For `when` give the time of an event about the process, or the time it was
    // created. Empty when the trace does not know. (There is no asking by id alone: Windows gives
    // the id of a process that has ended to another one soon.)
    std::wstring processName(u32 pid, u64 when) const;   // the short name the kernel logs
    // the full path of its program file (from the images it loaded first)
    std::wstring processImagePath(u32 pid, u64 when) const;

    // Every process start and end, on the trace thread, while the session runs. Set before start(), or
    // the first ones are missed. The listener must be quick. No lock of the tracer's is held during
    // the call: it may ask the tracer questions, but must not start or stop it.
    // There is one listener (the process history). While it is set, another is refused: false, and
    // the first goes on. An empty function takes it away.
    bool setProcessListener(std::function<void(const ProcLife&)> listener);

    // Network and disk totals since the session started: of the processes running now, by process
    // id (0: what could not be attributed to any). Events arrive up to a second late: for that long
    // an id that has changed hands still has the totals of the process that had it before, which
    // TraceIo::started tells. False when the trace is not running.
    bool processIo(std::unordered_map<u32, TraceIo>& out) const;
    // The same with everything needed to tell the processes apart, and including the last few
    // hundred that have ended.
    std::vector<TracedProcess> tracedProcesses() const;

    // Both since the session started; cheap enough to ask at any time.
    u64 eventsSeen() const;   // every event delivered by the kernel
    // Events that are missing: not delivered because the kernel's buffers were full, or dropped
    // here for lack of room or memory. At least this many - a buffer lost whole counts as one.
    // Updated once a second. As long as it is 0, everything has been seen.
    u64 eventsLost() const;

    // Diagnostics: how well names could be resolved, and what the name rundown produced.
    struct Stats {
        u64 fileNamesKnown = 0, keyNamesKnown = 0;     // table sizes
        u64 rundownFiles = 0, rundownKeys = 0;         // learned from the last rundown harvest
        u64 fileEvents = 0, fileUnnamed = 0;           // file events, and those whose path was unknown
        u64 registryEvents = 0, registryUnnamed = 0;   // registry events on a key whose path was unknown
        double rundownSeconds = 0;
    };
    Stats stats() const;

    // How an event reads, for the window and the command line tool alike (core/etw_text.cpp).
    static const wchar_t* opName(EvOp op);
    static const wchar_t* className(EvClass c);
    static std::wstring statusText(u32 status);
    // The detail column of an event ("Offset: 4,096, Length: 512", "Exit code: 0", ...).
    static std::wstring detail(const TraceEvent& e);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;   // (shared with the trace thread, which may outlive this object: see core/etw.cpp)
};

}   // namespace tw
