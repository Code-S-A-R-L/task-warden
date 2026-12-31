// The live kernel trace: runs the session, turns events into what the rest of the program asks for,
// and keeps the captured ones until they are collected. The pieces it is made of:
//   core/etw_session    starting and stopping sessions, and telling the copies of this program apart
//   core/etw_parse      from the bytes of an event to its fields
//   core/etw_processes  who a process id stands for, and what it has read, written and sent
//   core/etw_names      paths and keys, by number and by address
//   core/etw_text       how an event reads
#include "core/etw.h"

#include "core/etw_names.h"
#include "core/etw_parse.h"
#include "core/etw_processes.h"
#include "core/etw_session.h"
#include "core/process_token.h"
#include "core/resilience.h"

namespace tw {

namespace {

using etwparse::LifeOp;
using etwparse::Payload;

// SystemTraceControlGuid
constexpr GUID kKernelLoggerGuid = {0x9e814aad, 0x3204, 0x11d2, {0x9a, 0x82, 0x00, 0x60, 0x08, 0xa8, 0x69, 0x39}};

constexpr u64 MB = 1024 * 1024;
constexpr u64 kSecond = 10'000'000;   // in the unit event times have

constexpr u64 kSweepEvery = kSecond;
// a file operation whose end has not come by then is reported without it
constexpr u64 kRequestTimeout = 3 * kSecond;
constexpr size_t kMostRequests = 65536;       // file operations waited for at a time
constexpr size_t kForgetPerSweep = 20000;     // names, when there are too many or none are needed
constexpr u64 kNamesOutlive = 10 * kSecond;   // how long names stay after the last capture has ended

// Ceilings of the tables that events fill (see AgingTable): well above what a busy machine has open.
constexpr u64 kMostThreads = 262'144;
constexpr u64 kMostFileNames = 300'000;
constexpr u64 kMostKeyNameBytes = 64 * MB;
constexpr u64 kKeyNameOverhead = 80;   // bytes an entry takes besides its characters

constexpr size_t kQueueChunk = 4096;   // events
constexpr u32 kNoId = 0xFFFFFFFFu;     // a process or thread id in an event's header that says "none"

constexpr DWORD kThreadEndMs = 2000;     // how long the end of a trace thread is waited for
constexpr double kAttachSeconds = 3;     // and that the reader of a name rundown gets hold of its session
constexpr DWORD kRundownEndMs = 10000;   // and that it has read everything

// Events that nobody collects are kept up to this much memory; what comes after is counted as lost.
u64 queueLimit() {
    switch (budget()) {
        case Budget::Survival: return 2 * MB;
        case Budget::Lean: return 16 * MB;
        case Budget::Normal: return 64 * MB;
        case Budget::Full: return 112 * MB;
    }
    return 16 * MB;
}

// A session's buffers are memory of the kernel's that cannot be paged out. It begins with
// `minimum` of them and adds more, up to `maximum`, when events come faster than they are read.
struct KernelBuffers {
    u32 kb, minimum, maximum;
};
KernelBuffers liveBuffers() {
    switch (budget()) {
        case Budget::Survival: return {64, 16, 128};   // 1 to 8 MB
        case Budget::Lean: return {64, 16, 256};       // 1 to 16 MB
        case Budget::Normal: return {64, 64, 512};     // 4 to 32 MB
        case Budget::Full: return {64, 64, 1024};      // 4 to 64 MB
    }
    return {64, 16, 256};
}
// The names of everything that is open arrive in one burst, for which the buffers must be there.
KernelBuffers rundownBuffers() {
    switch (budget()) {
        case Budget::Survival: return {256, 4, 32};   // 1 to 8 MB
        case Budget::Lean: return {256, 16, 128};     // 4 to 32 MB
        case Budget::Normal: return {256, 64, 512};   // 16 to 128 MB
        case Budget::Full: return {256, 128, 1024};   // 32 to 256 MB
    }
    return {256, 16, 128};
}

constexpr u32 kFileFlags = EVENT_TRACE_FLAG_FILE_IO | EVENT_TRACE_FLAG_FILE_IO_INIT;

u32 kernelFlagsFor(u32 capture) {
    // What accounting and the process history live on is always on: processes; threads, because a
    // disk event names the thread that caused it and nothing else; and image loads, because the
    // first image a new process loads is its program file, which is how a process that has gone
    // before anyone could ask it still gets a full path.
    u32 f = EVENT_TRACE_FLAG_PROCESS | EVENT_TRACE_FLAG_THREAD | EVENT_TRACE_FLAG_IMAGE_LOAD |
            EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_DISK_IO;
    if (capture & (EventTracer::CFile | EventTracer::CDisk)) f |= EVENT_TRACE_FLAG_DISK_FILE_IO;   // the names of files
    if (capture & EventTracer::CFile) f |= kFileFlags;
    if (capture & EventTracer::CRegistry) f |= EVENT_TRACE_FLAG_REGISTRY;
    return f;
}

TraceProperties kernelProperties(const GUID& guid, u32 flags, const KernelBuffers& buffers, bool ownLogger) {
    TraceProperties p;
    p.withoutFile();
    p->Wnode.Guid = guid;
    p->BufferSize = buffers.kb;
    p->MinimumBuffers = buffers.minimum;
    p->MaximumBuffers = buffers.maximum;
    p->FlushTimer = 1;   // seconds
    p->LogFileMode = static_cast<ULONG>(EVENT_TRACE_REAL_TIME_MODE | (ownLogger ? EVENT_TRACE_SYSTEM_LOGGER_MODE : 0));
    p->EnableFlags = flags;
    return p;
}

// Which groups of kernel events a session of our own receives.
u32 setKernelGroups(const TraceSession& session, u32 flags) {
    ULONG masks[8] = {flags};
    const ULONG rc = TraceSetInformation(session.handle(), TraceSystemTraceEnableFlagsInfo, masks, sizeof(masks));
    if (rc == ERROR_SUCCESS) return rc;
    TraceProperties now;   // it may have just these already, from being started with them
    return queryTraceSession(session.name(), now) == ERROR_SUCCESS && now->EnableFlags == flags ? ERROR_SUCCESS : rc;
}

// Starts a session of our own that receives kernel events: several tools can have one at a time.
u32 startKernelSession(TraceSession& session, OwnSession kind, u32 flags, const KernelBuffers& buffers) {
    // The name is free, unless something is in the way that could not be told to be a leftover.
    // Whatever that is, it stays: the next name does as well.
    constexpr int kNames = 3;
    u32 rc = ERROR_ALREADY_EXISTS;
    for (int i = 0; i < kNames && rc == ERROR_ALREADY_EXISTS; ++i) {
        const SessionIdentity id = newSessionIdentity(kind);
        TraceProperties p = kernelProperties(id.guid, flags, buffers, true);
        rc = session.start(id.name, p);
    }
    if (rc == ERROR_SUCCESS) {
        rc = setKernelGroups(session, flags);
        if (rc != ERROR_SUCCESS) session.stop();
    }
    return rc;
}

// When a running process was created, by its own account. 0 when it does not say, or when the
// process with that id is one that came after `seen`.
u64 createdBefore(u32 pid, u64 seen) {
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!process || !GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) return 0;
    const u64 t = fileTimeToU64(created);
    return t <= seen ? t : 0;
}

// "\REGISTRY\USER\<sid>" of the user this process runs as.
std::wstring currentUserKey() {
    const std::wstring sid = ownUserSid();
    return sid.empty() ? std::wstring() : L"\\REGISTRY\\USER\\" + sid;
}

// The kernel's name for a key, the way people write it.
std::wstring readableKey(std::wstring_view key, const std::wstring& userKey) {
    constexpr std::wstring_view kMachine = L"\\REGISTRY\\MACHINE", kUsers = L"\\REGISTRY\\USER", kClasses = L"_Classes";
    if (startsWithI(key, kMachine)) return L"HKLM" + std::wstring(key.substr(kMachine.size()));
    if (!userKey.empty() && startsWithI(key, userKey)) {
        const std::wstring_view rest = key.substr(userKey.size());
        if (startsWithI(rest, kClasses)) return L"HKCU\\Software\\Classes" + std::wstring(rest.substr(kClasses.size()));
        if (rest.empty() || rest[0] == L'\\') return L"HKCU" + std::wstring(rest);
    }
    if (startsWithI(key, kUsers)) return L"HKU" + std::wstring(key.substr(kUsers.size()));
    return std::wstring(key);
}

// Waits for the end of a trace thread that has been told to end, for a while: ProcessTrace is
// Windows' code, and if it does not come back, the thread is left to itself. Everything such a
// thread uses belongs to it as well, and it does nothing any more to anything else.
void letGo(std::thread& thread, HANDLE done) {
    if (!thread.joinable()) return;
    if (WaitForSingleObject(done, kThreadEndMs) == WAIT_OBJECT_0)
        thread.join();
    else
        thread.detach();
}

}   // namespace

// ================================================================ Impl
// Three locks. ctlMu is for starting, stopping and changing the trace, and can be held for seconds;
// the other two are held for moments only: procMu for what is known about processes, evMu for the
// captured events and their names. Where two are needed they are taken in this order. The trace
// thread takes one at a time, and none while it calls the process listener.
struct EventTracer::Impl : std::enable_shared_from_this<EventTracer::Impl> {
    using Listener = std::function<void(const ProcLife&)>;

    // One run of the trace, from start() to its end. The trace thread owns it too: should that
    // thread have to be left behind (letGo), it still has everything it may touch.
    struct ThreadOwner {
        u32 pid = 0;
        u32 serial = 0;   // which process of that id (TracedProcesses::serialOf); 0: its start had not been seen yet
    };
    struct Run {
        std::shared_ptr<Impl> owner;
        TraceSession session;     // under ctlMu
        TraceConsumer consumer;   // under ctlMu
        u32 flags = 0;            // under ctlMu: what the kernel has been told to send
        std::wstring name;        // of the session. This and the next two are set before the thread starts
        bool shared = false;      // it is Windows' "NT Kernel Logger", which others may use as well
        TRACEHANDLE reading = INVALID_PROCESSTRACE_HANDLE;
        Handle done;   // set as the last thing the trace thread does
        std::thread thread;
        // false: nothing that still arrives counts. Turned off under procMu and evMu
        std::atomic<bool> live{false};
        std::atomic<bool> endedAlone{false};
        std::mutex listening;   // held while the listener is being called
        // The trace thread's own.
        AgingTable<u32, ThreadOwner> threads{kMostThreads};
        DevicePaths paths;
        u64 sweptAt = 0;     // event times, as the next one
        u64 idleSince = 0;   // since when nothing is captured; 0: something is
        double lossAskedAt = 0;
    };

    // The reading of a name rundown (see harvest), in the same way.
    struct Rundown {
        std::shared_ptr<Impl> owner;
        TraceConsumer consumer;
        TRACEHANDLE reading = INVALID_PROCESSTRACE_HANDLE;
        Handle heard;   // set when the session has handed over something
        Handle done;
        std::atomic<bool> live{true};
        std::atomic<bool> missed{false};      // a name was lost for lack of memory
        std::atomic<u64> files{0}, keys{0};   // names of what was open already
        // The reading thread's own.
        bool saidSo = false;   // `heard` has been set
        DevicePaths paths;
        void hear() {
            if (!saidSo) SetEvent(heard.get());
            saidSo = true;
        }
    };

    // A file operation waiting for the event that says how it ended.
    struct Request {
        TraceEvent event;
        u64 opened = 0;   // the file object a CreateFile is filling in
    };

    // ---- under ctlMu
    std::mutex ctlMu;
    bool closed = false;   // close() was called: start() refuses from then on
    std::shared_ptr<Run> run;
    bool filesHarvested = false, keysHarvested = false;   // the names of what was open before the trace are known

    // ---- under procMu
    mutable std::mutex procMu;
    TracedProcesses procs;
    std::shared_ptr<const Listener> listener;

    // ---- under evMu
    mutable std::mutex evMu;
    std::vector<std::vector<TraceEvent>> queue;   // in pieces, so that it can grow without being copied
    size_t queued = 0;
    // outlives a run: whoever has just collected events still asks for them
    TraceNames names;
    AgingTable<u64, u32> fileNames{kMostFileNames};              // file object or file key -> text id
    AgingTable<u64, std::wstring> keyNames{kMostKeyNameBytes};   // key control block -> full key path
    std::unordered_map<u64, Request> requests;                   // by IRP
    std::wstring userKey;                                        // see currentUserKey
    std::wstring problem;                                        // see lastError
    Stats st;

    // ---- any thread
    std::atomic<bool> active{false};
    std::atomic<u32> asked{0};       // the classes setCapture() was told
    std::atomic<u32> capturing{0};   // the ones that are being queued. Changed under evMu, as the next two
    std::atomic<bool> learnFiles{false}, learnKeys{false};   // the name tables are being kept up
    std::atomic<u64> seen{0}, dropped{0}, lostByKernel{0};
    // stop() is waiting: a harvest under way gives up
    const Handle interrupt{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const double qpcToUs = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1e6 / (double)f.QuadPart;
    }();

    bool wants(EvClass c) const { return (capturing.load(std::memory_order_relaxed) >> (u32)c) & 1; }

    // ================================================================ on the trace thread
    // Windows' code calls these, and an exception must not pass through it. The only one there can
    // be is a failed allocation: that event is lost, and counted.
    static void WINAPI eventCallback(PEVENT_RECORD record) noexcept {
        auto* r = static_cast<Run*>(record->UserContext);
        if (!r || !r->live.load(std::memory_order_relaxed)) return;
        try {
            r->owner->onEvent(*r, *record);
        } catch (...) {
            r->owner->dropped.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // After every buffer, so at least once a second. Returning FALSE ends ProcessTrace.
    static ULONG WINAPI bufferCallback(PEVENT_TRACE_LOGFILEW log) noexcept {
        auto* r = static_cast<Run*>(log->Context);
        if (!r || !r->live.load()) return FALSE;
        heartbeat();   // (a buffer of events has been dealt with: this thread is at work, not in a loop)
        const double now = monotonicSeconds();
        if (now - r->lossAskedAt < 1.0) return TRUE;
        r->lossAskedAt = now;
        try {
            TraceProperties state;
            if (queryTraceSession(r->name, state) == ERROR_SUCCESS) r->owner->lostByKernel.store(state.lost());
        } catch (...) {
            // The figure stays as it is until the next time.
        }
        return TRUE;
    }

    static void consume(const std::shared_ptr<Run>& r) noexcept {
        SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" event trace");
        setThreadRole(ThreadRole::Background);
        const ULONG rc = ProcessTrace(&r->reading, 1, nullptr, nullptr);
        // It returns when stop() has ended the session, but also when anybody else has.
        if (r->live.exchange(false)) r->owner->endedByItself(*r, rc);
        SetEvent(r->done.get());
    }

    void endedByItself(Run& r, ULONG rc) noexcept {
        active.store(false);
        r.endedAlone.store(true);
        try {
            // If it was the reading that failed, the session is still there and nobody reads it.
            // (One called "NT Kernel Logger" is somebody else's by now if ours has ended.)
            if (!r.shared || rc != ERROR_SUCCESS) stopTraceSession(r.name);
            std::wstring why = rc == ERROR_SUCCESS ? std::wstring(L"The kernel trace was stopped by another program.")
                                                   : L"The kernel trace has ended: " + errorMessage(rc);
            std::lock_guard lk(evMu);
            problem = std::move(why);
        } catch (...) {
            // Out of memory: running() says that it has ended, if not why.
        }
    }

    void onEvent(Run& r, const EVENT_RECORD& record) {
        seen.fetch_add(1, std::memory_order_relaxed);
        const EVENT_HEADER& h = record.EventHeader;
        if (h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) return;   // (see etw_parse.h)
        const Payload p{static_cast<const u8*>(record.UserData), record.UserDataLength, h.EventDescriptor.Opcode,
                        h.EventDescriptor.Version};
        const u64 ts = (u64)h.TimeStamp.QuadPart;
        using Source = etwparse::KernelSource;
        switch (etwparse::kernelSource(h.ProviderId)) {
            case Source::Process: onProcess(r, p, ts, h.ProcessId); break;
            case Source::Thread: onThread(r, p); break;
            case Source::Image: onImage(r, p, ts, h.ThreadId); break;
            case Source::File: onFile(r, p, ts, h.ProcessId, h.ThreadId); break;
            case Source::Disk: onDisk(r, p, ts); break;
            case Source::Registry: onRegistry(r, p, ts, h.ProcessId, h.ThreadId); break;
            case Source::Tcp: onNetwork(r, true, p, ts); break;
            case Source::Udp: onNetwork(r, false, p, ts); break;
            case Source::None: break;
        }
        // (Going back a little is normal for events of different processors; going back far is not.)
        if (ts >= r.sweptAt + kSweepEvery || ts + kRequestTimeout < r.sweptAt) sweep(r, ts);
    }

    // ---- queueing (evMu held)
    void enqueue(const TraceEvent& e) {
        if (names.isOwnSpool(e.path)) return;
        if (queued * sizeof(TraceEvent) >= queueLimit()) {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (queue.empty() || queue.back().size() >= kQueueChunk) queue.emplace_back().reserve(kQueueChunk);
        queue.back().push_back(e);
        ++queued;
    }

    void sweep(Run& r, u64 now) {
        r.sweptAt = now;
        std::lock_guard lk(evMu);
        if (!r.live.load(std::memory_order_relaxed)) return;
        for (auto it = requests.begin(); it != requests.end();) {
            if (now > it->second.event.time + kRequestTimeout) {
                enqueue(it->second.event);   // never completed: report with an unknown result
                it = requests.erase(it);
            } else {
                ++it;
            }
        }
        // While nothing is captured the names are of no use, once whoever collected the last events
        // has had the time to ask for theirs. Otherwise they only have to stay within the limit,
        // which gets lower when memory gets short.
        const bool idle = !capturing.load() && !learnFiles.load() && !queued;
        if (!idle)
            r.idleSince = 0;
        else if (!r.idleSince)
            r.idleSince = now;
        const bool unused = idle && now > r.idleSince + kNamesOutlive;
        names.trim(kForgetPerSweep, unused ? 0 : TraceNames::limit());
    }

    // ---- processes and threads
    void onProcess(Run& r, const Payload& p, u64 ts, u32 creatorPid) {
        etwparse::ProcessEvent e;
        // (the listing at the end of a session says nothing new)
        if (p.opcode < (u8)LifeOp::Start || p.opcode >= (u8)LifeOp::RunningAtEnd) return;
        if (!etwparse::decodeProcess(p, e)) {
            // a start or an end nobody will hear of: that must not pass for "everything seen"
            dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const u64 created = e.op == LifeOp::RunningAtBegin ? createdBefore(e.pid, ts) : 0;
        {
            std::lock_guard lk(procMu);
            if (!r.live.load(std::memory_order_relaxed)) return;
            if (e.op == LifeOp::Start)
                procs.start(e.pid, ts, e.imageName);
            else if (e.op == LifeOp::End)
                procs.end(e.pid, ts);
            else
                procs.running(e.pid, created, ts, e.imageName);
        }
        ProcLife life;
        life.what = e.op == LifeOp::Start ? ProcLife::What::Start
                    : e.op == LifeOp::End ? ProcLife::What::End
                                          : ProcLife::What::Running;
        life.time = ts;
        life.pid = e.pid;
        life.ppid = e.ppid;
        life.creatorPid = e.op == LifeOp::Start && creatorPid != kNoId ? creatorPid : 0;
        life.session = e.session;
        life.exitCode = e.exitStatus;
        life.imageName = e.imageName;
        life.commandLine = e.commandLine;
        life.userSid = std::move(e.sid);
        tell(r, life);

        if (e.op == LifeOp::RunningAtBegin || !wants(EvClass::Process)) return;
        TraceEvent out;
        out.time = ts;
        out.pid = e.pid;
        out.cls = EvClass::Process;
        out.op = e.op == LifeOp::Start ? EvOp::ProcessStart : EvOp::ProcessExit;
        out.status = 0;
        out.a = e.op == LifeOp::Start ? e.ppid : e.exitStatus;
        queueNamed(r, out, e.op == LifeOp::Start && !e.commandLine.empty() ? e.commandLine : e.imageName);
    }

    // The listener is somebody else's code: it is called with no lock held that a function of the
    // tracer takes, and not any more once the run is over.
    void tell(Run& r, const ProcLife& life) {
        std::shared_ptr<const Listener> to;
        {
            std::lock_guard lk(procMu);
            to = listener;
        }
        if (!to || !*to) return;
        std::lock_guard calling(r.listening);
        if (r.live.load()) (*to)(life);
    }

    void onThread(Run& r, const Payload& p) {
        etwparse::ThreadEvent e;
        if (!etwparse::decodeThread(p, e)) return;
        if (e.op == LifeOp::End || e.op == LifeOp::RunningAtEnd) {
            r.threads.erase(e.tid);
            return;
        }
        u32 serial = 0;
        {
            std::lock_guard lk(procMu);
            serial = procs.serialOf(e.pid);
        }
        r.threads.set(e.tid, ThreadOwner{e.pid, serial});
    }

    // The process a thread belongs to (procMu held); 0 when that is not known. The end of a thread
    // can go unreported and its id go to another one: a process that is not the one the thread was
    // seen in, or has been gone for a while, is not the answer.
    u32 processOf(Run& r, u32 tid, u64 when) {
        const ThreadOwner* owner = tid ? r.threads.find(tid) : nullptr;
        if (!owner) return 0;
        const TracedProcesses::Process* process = procs.at(owner->pid, when);
        const bool same = !owner->serial || (process && process->serial == owner->serial);
        return same ? owner->pid : 0;
    }

    void onImage(Run& r, const Payload& p, u64 ts, u32 tid) {
        etwparse::ImageEvent e;
        if (!etwparse::decodeImage(p, e)) return;
        bool asProgram = false;
        if (e.load) {
            std::lock_guard lk(procMu);
            asProgram = procs.wantsImage(e.pid);
        }
        const bool capture = wants(EvClass::Image);
        if (!asProgram && !capture) return;
        const std::wstring path = r.paths.toDos(p.text(e.pathOffset));
        if (asProgram) {
            std::lock_guard lk(procMu);
            if (r.live.load(std::memory_order_relaxed)) procs.image(e.pid, path);
        }
        if (!capture) return;
        TraceEvent out;
        out.time = ts;
        out.pid = e.pid;
        out.tid = tid;
        out.cls = EvClass::Image;
        out.op = e.load ? EvOp::ImageLoad : EvOp::ImageUnload;
        out.status = 0;
        out.a = e.base;
        out.b = e.size;
        queueNamed(r, out, path);
    }

    // Queues an event about something that is named by a text.
    void queueNamed(Run& r, TraceEvent& e, const std::wstring& text) {
        std::lock_guard lk(evMu);
        if (!r.live.load(std::memory_order_relaxed) || !wants(e.cls)) return;
        e.path = names.intern(text);
        enqueue(e);
    }

    // ---- network and disk
    void onNetwork(Run& r, bool tcp, const Payload& p, u64 ts) {
        etwparse::NetworkEvent e;
        if (!etwparse::decodeNetwork(tcp, p, e)) return;
        const bool sent = e.op == EvOp::TcpSend || e.op == EvOp::UdpSend,
                   received = e.op == EvOp::TcpReceive || e.op == EvOp::UdpReceive;
        if (sent || received) {
            std::lock_guard lk(procMu);
            if (!r.live.load(std::memory_order_relaxed)) return;
            TraceIo& io = procs.io(e.pid, ts);
            (sent ? io.netSent : io.netRecv) += e.size;
        }
        if (!wants(EvClass::Network)) return;
        TraceEvent out;
        out.time = ts;
        out.pid = e.pid;
        out.cls = EvClass::Network;
        out.op = e.op;
        out.status = 0;
        out.a = e.size;
        queueNamed(r, out, etwparse::endpointsText(e));
    }

    void onDisk(Run& r, const Payload& p, u64 ts) {
        etwparse::DiskEvent e;
        if (!etwparse::decodeDisk(p, e)) return;
        u32 pid = 0;
        {
            // The process in the event's header is only the one that happened to be running when
            // the disk was done: what cannot be told by the thread is counted for nobody (id 0).
            std::lock_guard lk(procMu);
            if (!r.live.load(std::memory_order_relaxed)) return;
            pid = processOf(r, e.tid, ts);
            TraceIo& io = procs.io(pid, ts);
            (e.read ? io.diskRead : io.diskWritten) += e.size;
        }
        if (!wants(EvClass::Disk)) return;
        constexpr double kLongest = 4.0e9;   // microseconds, what durationUs can hold
        TraceEvent out;
        out.time = ts;
        out.pid = pid;
        out.tid = e.tid;
        out.cls = EvClass::Disk;
        out.op = e.read ? EvOp::DiskRead : EvOp::DiskWrite;
        out.status = 0;
        out.a = e.offset;
        out.b = e.size;
        out.durationUs = (u32)std::min(kLongest, (double)e.responseTicks * qpcToUs);
        std::lock_guard lk(evMu);
        if (!r.live.load(std::memory_order_relaxed) || !wants(EvClass::Disk)) return;
        out.path = fileAt(e.fileObject);
        if (!out.path) out.path = names.intern(format(L"Disk %u", e.disk));
        enqueue(out);
    }

    // ---- registry
    void onRegistry(Run& r, const Payload& p, u64 ts, u32 pid, u32 tid) {
        etwparse::RegistryEvent e;
        if (!etwparse::decodeRegistry(p, e)) return;
        using Kind = etwparse::RegistryEvent::Kind;
        std::wstring name = e.kind == Kind::NameGone ? std::wstring() : p.text(e.pathOffset);
        std::lock_guard lk(evMu);
        if (!r.live.load(std::memory_order_relaxed)) return;
        if (e.kind == Kind::NameGone) {
            keyNames.erase(e.key);
            return;
        }
        if (e.kind == Kind::Name) {
            if (learnKeys.load()) setKeyName(e.key, std::move(name));
            return;
        }
        if (!wants(EvClass::Registry)) return;
        ++st.registryEvents;
        if (!startsWithI(name, L"\\REGISTRY") && e.key) {   // relative to a key that is open
            if (const std::wstring* parent = keyNames.find(e.key))
                name = name.empty() ? *parent : *parent + L"\\" + name;
            else
                ++st.registryUnnamed;   // which was opened before we could learn its name
        }
        TraceEvent out;
        out.time = ts;
        out.pid = pid;
        out.tid = tid;
        out.cls = EvClass::Registry;
        out.op = e.op;
        out.status = e.status;
        out.a = e.index;
        out.path = names.intern(readableKey(name, userKey));
        enqueue(out);
    }

    void setKeyName(u64 key, std::wstring&& name) {   // evMu held
        const u64 cost = name.size() * sizeof(wchar_t) + kKeyNameOverhead;
        keyNames.set(key, std::move(name), cost);
    }

    // ---- files
    // The name of the file an address stands for (evMu held); 0 when it is not known, or no longer.
    u32 fileAt(u64 address) {
        const u32* id = address ? fileNames.find(address) : nullptr;
        return id && names.use(*id) ? *id : 0;
    }

    void onFile(Run& r, const Payload& p, u64 ts, u32 headerPid, u32 headerTid) {
        etwparse::FileEvent e;
        if (!etwparse::decodeFile(p, e)) return;
        using Kind = etwparse::FileEvent::Kind;
        const bool capture = wants(EvClass::File), learn = learnFiles.load(std::memory_order_relaxed);
        if (!capture && !learn) return;
        std::wstring path;
        if (e.pathOffset) path = r.paths.toDos(p.text(e.pathOffset));
        u32 pid = headerPid;
        if (capture && e.kind == Kind::Operation && headerPid == kNoId) {
            std::lock_guard lk(procMu);
            pid = processOf(r, e.tid, ts);
        }

        std::lock_guard lk(evMu);
        if (!r.live.load(std::memory_order_relaxed)) return;
        switch (e.kind) {
            case Kind::Name:
                if (learnFiles.load() && !path.empty()) fileNames.set(e.object, names.intern(path));
                return;
            case Kind::NameGone: fileNames.erase(e.object); return;
            case Kind::Completed: complete(e, ts); return;
            case Kind::Operation: break;
        }
        u32 file = 0;
        if (e.pathOffset) {
            file = names.intern(path);
            if (e.object && file && learnFiles.load()) fileNames.set(e.object, file);
        } else {
            file = fileAt(e.key);
            if (!file) file = fileAt(e.object);
        }
        if (e.closes) fileNames.erase(e.object);   // the address can be reused after this
        if (!wants(EvClass::File)) return;
        ++st.fileEvents;
        if (!file) ++st.fileUnnamed;
        Request request;
        TraceEvent& out = request.event;
        out.time = ts;
        out.pid = pid;
        out.tid = headerTid != kNoId ? headerTid : e.tid;
        out.cls = EvClass::File;
        out.op = e.op;
        out.path = file;
        out.a = e.a;
        out.b = e.b;
        if (e.op == EvOp::FileCreate) request.opened = e.object;
        if (!e.irp || requests.size() >= kMostRequests) {
            enqueue(out);
            return;
        }
        // Reported when its end arrives, or after a while without. If one is still waiting under
        // this IRP, its end was lost: the kernel would not be using the IRP again otherwise.
        const auto [it, added] = requests.try_emplace(e.irp, request);
        if (!added) {
            enqueue(it->second.event);
            it->second = request;
        }
    }

    // A file operation has ended (evMu held).
    void complete(const etwparse::FileEvent& e, u64 ts) {
        auto it = requests.find(e.irp);
        if (it == requests.end()) return;
        const Request request = it->second;
        requests.erase(it);
        TraceEvent out = request.event;
        out.status = e.status;
        out.durationUs = ts > out.time ? (u32)std::min<u64>(0xFFFFFFFFull, (ts - out.time) / 10) : 0;
        if ((out.op == EvOp::FileRead || out.op == EvOp::FileWrite) && e.status == 0) out.b = e.transferred;
        // A file that could not be opened is never closed either: its object is forgotten here.
        if (request.opened && (LONG)e.status < 0) fileNames.erase(request.opened);
        enqueue(out);
    }

    // ================================================================ name rundown
    // Names of files and registry keys that were already open are only enumerated by the kernel
    // when a logger session stops. To resolve them in a live trace, run a throw-away session and
    // stop it immediately, collecting just the name records it emits on the way out.
    static void WINAPI rundownCallback(PEVENT_RECORD record) noexcept {
        auto* r = static_cast<Rundown*>(record->UserContext);
        if (!r || !r->live.load()) return;
        r->hear();
        try {
            r->owner->learn(*r, *record);
        } catch (...) {   // out of memory (see eventCallback)
            r->missed.store(true);
        }
    }

    static ULONG WINAPI rundownBufferCallback(PEVENT_TRACE_LOGFILEW log) noexcept {
        auto* r = static_cast<Rundown*>(log->Context);
        if (!r || !r->live.load()) return FALSE;
        heartbeat();
        r->hear();
        return TRUE;
    }

    static void readRundown(const std::shared_ptr<Rundown>& r) noexcept {
        SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" name rundown");
        setThreadRole(ThreadRole::Background);
        ProcessTrace(&r->reading, 1, nullptr, nullptr);   // returns once the stopped session has been read to its end
        SetEvent(r->done.get());
    }

    // Meanwhile the trace itself keeps the tables up to date: what it knows is newer.
    void learn(Rundown& r, const EVENT_RECORD& record) {
        const EVENT_HEADER& h = record.EventHeader;
        if (h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) return;
        const Payload p{static_cast<const u8*>(record.UserData), record.UserDataLength, h.EventDescriptor.Opcode,
                        h.EventDescriptor.Version};
        const etwparse::KernelSource source = etwparse::kernelSource(h.ProviderId);
        if (source == etwparse::KernelSource::File) {
            etwparse::FileEvent e;
            if (!etwparse::decodeFile(p, e) || e.kind != etwparse::FileEvent::Kind::Name) return;
            const std::wstring path = r.paths.toDos(p.text(e.pathOffset));
            std::lock_guard lk(evMu);
            if (!r.live.load(std::memory_order_relaxed) || !learnFiles.load()) return;
            if (!path.empty() && !fileNames.contains(e.object)) fileNames.set(e.object, names.intern(path));
            if (e.listed) r.files.fetch_add(1);
        } else if (source == etwparse::KernelSource::Registry) {
            etwparse::RegistryEvent e;
            if (!etwparse::decodeRegistry(p, e) || e.kind != etwparse::RegistryEvent::Kind::Name) return;
            std::wstring name = p.text(e.pathOffset);
            std::lock_guard lk(evMu);
            if (!r.live.load(std::memory_order_relaxed) || !learnKeys.load()) return;
            if (!keyNames.contains(e.key)) setKeyName(e.key, std::move(name));
            if (e.listed) r.keys.fetch_add(1);
        }
    }

    // True when everything asked for has been read; otherwise it is tried again the next time.
    // (ctlMu held)
    bool harvest(bool files, bool keys) {
        u32 flags = 0;
        if (files) flags |= EVENT_TRACE_FLAG_DISK_IO | EVENT_TRACE_FLAG_DISK_FILE_IO | kFileFlags;
        if (keys) flags |= EVENT_TRACE_FLAG_REGISTRY;
        const double began = monotonicSeconds();
        const auto r = std::make_shared<Rundown>();
        r->owner = shared_from_this();
        r->heard.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        r->done.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!r->heard || !r->done || !interrupt) return false;

        TraceSession session;   // (stopped whichever way this ends)
        if (startKernelSession(session, OwnSession::NameRundown, flags, rundownBuffers()) != ERROR_SUCCESS)
            return false;
        if (!r->consumer.openLive(session.name(), rundownCallback, rundownBufferCallback, r.get())) return false;
        r->reading = r->consumer.handle();
        std::thread reader;
        try {
            reader = std::thread([r] { readRundown(r); });
        } catch (const std::system_error&) {
            return false;
        }
        const ScopeExit finish{[&] {
            {
                std::lock_guard lk(evMu);
                r->live.store(false);
            }
            r->consumer.close();
            letGo(reader, r->done.get());
        }};

        // The records written when the session stops only reach a reader that is attached to it, and
        // the first thing it is handed is the proof that it is. Asking for what is in the buffers
        // saves waiting for the second after which they are handed over anyway.
        const HANDLE attached[] = {interrupt.get(), r->heard.get()};
        DWORD what = WAIT_TIMEOUT;
        while (what == WAIT_TIMEOUT && monotonicSeconds() - began < kAttachSeconds) {
            flushTraceSession(session.name());
            what = WaitForMultipleObjects(_countof(attached), attached, FALSE, 50);
        }
        if (what == WAIT_OBJECT_0) return false;   // the trace is being stopped

        // Stopping is what makes the kernel write the records. If it cannot be stopped, the reader
        // would wait for the end of it for ever; it is made to end by closing the trace (above).
        TraceProperties last;
        if (session.stop(&last) != ERROR_SUCCESS) return false;
        const HANDLE finished[] = {interrupt.get(), r->done.get()};
        const bool read =
            WaitForMultipleObjects(_countof(finished), finished, FALSE, kRundownEndMs) == WAIT_OBJECT_0 + 1;
        const u64 gotFiles = r->files.load(), gotKeys = r->keys.load();
        {
            std::lock_guard lk(evMu);
            st.rundownFiles = gotFiles;
            st.rundownKeys = gotKeys;
            st.rundownSeconds = monotonicSeconds() - began;
        }
        return read && !last.lost() && !r->missed.load() && (!files || gotFiles) && (!keys || gotKeys);
    }

    // ================================================================ control (ctlMu held)
    // Which name tables are kept up. One that is not needed is dropped: it is large, and without
    // the events that keep it up it would soon be wrong.
    void setLearning(bool files, bool keys) {
        AgingTable<u64, u32> oldFiles{kMostFileNames};   // (freed after the lock is released)
        AgingTable<u64, std::wstring> oldKeys{kMostKeyNameBytes};
        std::lock_guard lk(evMu);
        learnFiles.store(files);
        learnKeys.store(keys);
        if (!files) {
            fileNames.swap(oldFiles);
            filesHarvested = false;
        }
        if (!keys) {
            keyNames.swap(oldKeys);
            keysHarvested = false;
        }
    }

    void setCapturing(u32 classes) {
        std::lock_guard lk(evMu);
        capturing.store(classes);
        if (!(classes & CFile)) requests.clear();   // nothing more is to be reported
    }

    // Tells the kernel what to send. `run->flags` stays at what it has accepted.
    std::wstring setFlags(u32 flags) {
        if (flags == run->flags) return {};
        u32 rc = ERROR_SUCCESS;
        if (!run->shared) {
            rc = setKernelGroups(run->session, flags);
        } else {
            TraceProperties p = kernelProperties(kKernelLoggerGuid, flags, liveBuffers(), false);
            rc = ControlTraceW(run->session.handle(), nullptr, p.get(), EVENT_TRACE_CONTROL_UPDATE);
        }
        if (rc != ERROR_SUCCESS) return L"Windows did not change what the kernel trace records: " + errorMessage(rc);
        run->flags = flags;
        return {};
    }

    std::wstring applyCapture(u32 wanted) {
        constexpr u32 kNeedFileNames = CFile | CDisk, kNeedNames = kNeedFileNames | CRegistry;
        const u32 before = capturing.load();
        // First the kernel sends what the old and the new classes need and the names in it are
        // learned; then the names of what is open already are fetched. In this order nothing that is
        // opened meanwhile is missed. Only then are the events reported that would have no names.
        setLearning((before | wanted) & kNeedFileNames, (before | wanted) & CRegistry);
        std::wstring error = setFlags(kernelFlagsFor(before | wanted));
        u32 granted = wanted;
        if ((run->flags & kFileFlags) != kFileFlags) granted &= ~CFile;
        if (!(run->flags & EVENT_TRACE_FLAG_REGISTRY)) granted &= ~CRegistry;
        // (Disk events come without the names of files as well; they then say only which disk.)
        const bool fileNamesCome = (run->flags & EVENT_TRACE_FLAG_DISK_FILE_IO) && (granted & kNeedFileNames),
                   keyNamesCome = (granted & CRegistry) != 0;
        setCapturing(granted & (before | ~kNeedNames));
        const bool files = fileNamesCome && !filesHarvested, keys = keyNamesCome && !keysHarvested;
        if ((files || keys) && harvest(files, keys)) {
            filesHarvested = filesHarvested || files;
            keysHarvested = keysHarvested || keys;
        }
        setCapturing(granted);
        setLearning(fileNamesCome, keyNamesCome);
        const std::wstring second = setFlags(kernelFlagsFor(granted));
        return error.empty() ? second : error;
    }

    // Everything that is counted or known since the session started. What nobody has collected of
    // an earlier session goes too; the names stay, for those who did collect.
    void reset() {
        TracedProcesses oldProcs;
        std::vector<std::vector<TraceEvent>> oldQueue;
        std::wstring key = currentUserKey();
        {
            std::lock_guard lk(procMu);
            std::swap(procs, oldProcs);
        }
        {
            std::lock_guard lk(evMu);
            queue.swap(oldQueue);
            queued = 0;
            userKey = std::move(key);
            problem.clear();
            st = Stats{};
        }
        setCapturing(0);
        setLearning(false, false);
        seen.store(0);
        dropped.store(0);
        lostByKernel.store(0);
    }

    // Returns an error message, or nothing.
    std::wstring begin() {
        endRun();   // what is left of a session that ended by itself
        if (!haveDll(L"advapi32.dll")) return L"Windows' tracing interface is not available.";
        if (!isElevated()) return L"Activity tracing needs administrator rights.";
        stopLeftoverTraceSessions();
        const bool privileged = enablePrivilege(SE_SYSTEM_PROFILE_NAME);

        const auto r = std::make_shared<Run>();   // (stops the session again when this ends early)
        r->owner = shared_from_this();
        r->done.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!r->done) return errorMessage(GetLastError());
        r->flags = kernelFlagsFor(asked.load());
        const u32 rc = startKernelSession(r->session, OwnSession::KernelTrace, r->flags, liveBuffers());
        if (rc != ERROR_SUCCESS) {
            // Windows runs only a few such sessions at a time. The classic one, which has a place of
            // its own, may still be free; if another tool is using it, it stays with that tool.
            TraceProperties p = kernelProperties(kKernelLoggerGuid, r->flags, liveBuffers(), false);
            r->shared = true;
            const u32 classic = r->session.start(KERNEL_LOGGER_NAMEW, p, true);
            if (classic != ERROR_SUCCESS)
                return L"The kernel trace could not be started: " + errorMessage(rc) +
                       L" Windows' shared kernel logger is not available either: " +
                       (classic == ERROR_ALREADY_EXISTS ? std::wstring(L"another tool is using it.")
                                                        : errorMessage(classic)) +
                       (privileged ? L"" : L" (This account does not have the right to profile the system.)");
        }
        r->name = r->session.name();
        if (!r->consumer.openLive(r->name, eventCallback, bufferCallback, r.get()))
            return L"The kernel trace could not be read: " + errorMessage(GetLastError());
        r->reading = r->consumer.handle();

        reset();
        r->live.store(true);
        run = r;
        try {
            r->thread = std::thread([r] { consume(r); });
        } catch (const std::system_error&) {
            endRun();
            return L"The kernel trace could not be started: Windows has no thread to spare.";
        }
        active.store(true);
        const std::wstring refused = applyCapture(asked.load());
        std::unique_lock lk(evMu);
        if (r->live.load()) {
            if (!refused.empty()) problem = refused;   // accounting runs; some classes cannot be captured
            return {};
        }
        // The session was there, but reading it came to an end at once.
        const std::wstring why =
            problem.empty() ? std::wstring(L"The kernel trace ended as soon as it had begun.") : problem;
        lk.unlock();
        endRun();
        return why;
    }

    void endRun() noexcept {
        if (!run) return;
        const std::shared_ptr<Run> r = std::move(run);
        run.reset();
        {
            // Whoever is dealing with an event finishes it; nothing that comes after is taken.
            std::scoped_lock lk(procMu, evMu);
            r->live.store(false);
            capturing.store(0);
        }
        active.store(false);
        try {
            if (r->shared && r->endedAlone.load())
                r->session.forget();
            else
                r->session.stop();
        } catch (...) {
            // Out of memory: tried again when `r` goes, and by the next start().
        }
        r->consumer.close();
        letGo(r->thread, r->done.get());
        // Should the thread have been left behind, a call of the listener it was in the middle of
        // has returned after this, and there will not be another.
        std::lock_guard called(r->listening);
    }
};

// ================================================================ EventTracer
EventTracer::EventTracer() : impl_(std::make_shared<Impl>()) {}

EventTracer::~EventTracer() {
    try {
        stop();
    } catch (...) {
        // Out of memory while tidying up, which is after the session has been stopped.
    }
}

bool EventTracer::running() const {
    return impl_->active.load();
}

std::wstring EventTracer::lastError() const {
    std::lock_guard lk(impl_->evMu);
    return impl_->problem;
}

bool EventTracer::start(std::wstring& error) {
    Impl& d = *impl_;
    std::lock_guard ctl(d.ctlMu);
    if (d.closed) {
        error = L"Task Warden is closing.";
        return false;
    }
    if (d.active.load()) return true;
    std::wstring why;
    try {
        why = d.begin();
    } catch (const std::bad_alloc&) {
        d.endRun();
        why = L"There is not enough memory.";
    }
    if (why.empty()) return true;
    error = std::move(why);
    return false;
}

// The kernel session belongs to the machine, not to this process: one that is left running when
// the process ends stays, with nobody reading it. So the end of the program closes the tracer
// for good - a start() still under way on another thread finishes first (the lock), is stopped
// here, and none can follow.
void EventTracer::close() {
    Impl& d = *impl_;
    if (d.interrupt) SetEvent(d.interrupt.get());
    {
        std::lock_guard ctl(d.ctlMu);
        d.closed = true;
    }
    stop();
}

void EventTracer::stop() {
    Impl& d = *impl_;
    if (d.interrupt) SetEvent(d.interrupt.get());   // a harvest of names under way would hold the lock for seconds
    std::lock_guard ctl(d.ctlMu);
    if (d.interrupt) ResetEvent(d.interrupt.get());
    d.endRun();
    d.setCapturing(0);
    d.setLearning(false, false);
    std::lock_guard lk(d.evMu);
    d.problem.clear();
}

std::wstring EventTracer::setCapture(u32 classMask) {
    Impl& d = *impl_;
    std::lock_guard ctl(d.ctlMu);
    classMask &= CAll;
    d.asked.store(classMask);
    if (!d.run || !d.active.load()) return {};   // the next start() goes by it
    return d.applyCapture(classMask);
}

u32 EventTracer::capture() const {
    return impl_->asked.load();
}

// ---------------------------------------------------------------- captured events and their names
size_t EventTracer::drain(std::vector<TraceEvent>& out) {
    Impl& d = *impl_;
    std::vector<std::vector<TraceEvent>> taken;
    size_t n = 0;
    {
        std::lock_guard lk(d.evMu);
        n = d.queued;
        if (!n) return 0;
        out.reserve(out.size() + n);   // first, so that nothing is lost when there is no memory for it
        taken.swap(d.queue);
        d.queued = 0;
    }
    for (const auto& chunk : taken)
        out.insert(out.end(), chunk.begin(), chunk.end());
    return n;
}

std::wstring EventTracer::text(u32 id) const {
    Impl& d = *impl_;
    std::lock_guard lk(d.evMu);
    const std::wstring* text = d.names.find(id);
    return text ? *text : std::wstring();
}

EventTracer::Stats EventTracer::stats() const {
    Impl& d = *impl_;
    std::lock_guard lk(d.evMu);
    Stats out = d.st;
    out.fileNamesKnown = d.fileNames.size();
    out.keyNamesKnown = d.keyNames.size();
    return out;
}

// ---------------------------------------------------------------- processes
std::wstring EventTracer::processName(u32 pid, u64 when) const {
    std::lock_guard lk(impl_->procMu);
    const TracedProcesses::Process* p = impl_->procs.at(pid, when);
    return p ? p->name : std::wstring();
}

std::wstring EventTracer::processImagePath(u32 pid, u64 when) const {
    std::lock_guard lk(impl_->procMu);
    const TracedProcesses::Process* p = impl_->procs.at(pid, when);
    return p ? p->image : std::wstring();
}

bool EventTracer::setProcessListener(std::function<void(const ProcLife&)> listener) {
    auto shared = listener ? std::make_shared<const Impl::Listener>(std::move(listener)) : nullptr;
    std::lock_guard lk(impl_->procMu);
    // whoever set the first one would never know that it hears nothing any more
    if (shared && impl_->listener) return false;
    impl_->listener.swap(shared);   // (the old one goes after the lock)
    return true;
}

bool EventTracer::processIo(std::unordered_map<u32, TraceIo>& out) const {
    Impl& d = *impl_;
    if (!d.active.load()) return false;
    out.clear();
    std::lock_guard lk(d.procMu);
    for (const auto& [pid, p] : d.procs.present()) {
        if (!p.io.netSent && !p.io.netRecv && !p.io.diskRead && !p.io.diskWritten) continue;
        TraceIo& io = out[pid] = p.io;
        io.started = p.started;
    }
    return true;
}

std::vector<TracedProcess> EventTracer::tracedProcesses() const {
    Impl& d = *impl_;
    std::vector<TracedProcess> out;
    std::lock_guard lk(d.procMu);
    out.reserve(d.procs.gone().size() + d.procs.present().size());
    for (const auto& p : d.procs.gone())
        out.push_back(TracedProcess{p.pid, p.started, true, p.name, p.io});
    for (const auto& [pid, p] : d.procs.present())
        out.push_back(TracedProcess{pid, p.started, false, p.name, p.io});
    return out;
}

u64 EventTracer::eventsSeen() const {
    return impl_->seen.load();
}

u64 EventTracer::eventsLost() const {
    return impl_->dropped.load() + impl_->lostByKernel.load();
}

}   // namespace tw
