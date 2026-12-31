// Processes: what a sample says about each of them, and the sampler that takes the samples. One
// background thread produces snapshots of every process plus system-wide statistics; a snapshot
// never changes once it has been handed out.
//
// The parts:
//   core/process.h, process.cpp     these data types
//   core/process_sampler.cpp        the sampler (the hot path)
//   core/process_lookups.*          the thread that asks Windows' services for it: account names, hosted services
//   core/process_facts.*            questions about one process, and what counts as a part of Windows
//   core/process_vital.h            the rule for what Windows cannot do without
//   core/process_token.*            who a process runs as
//   core/process_actions.*          ending, suspending, restarting, priority, dumps, ...
//   core/process_windows.*          from a window to its program and back; the rescue screen's desktop
//   core/process_launch.*           starting programs and opening files for the user
//                                   (core/process_start.h: the call itself)
// This header brings what a view or a command needs: the types, the sampler, and the last three.
#pragma once

#include "core/common.h"
#include "core/etw_io.h"
#include "core/process_token.h"
#include "core/sysinfo.h"

namespace tw {

enum ProcFlag : u32 {
    PF_Elevated = 1u << 0,        // its token is elevated: administrator rights, or an account of Windows itself
    PF_Wow64 = 1u << 1,           // 32-bit process on 64-bit Windows
    PF_Packaged = 1u << 2,        // MSIX / UWP package identity
    PF_Suspended = 1u << 3,       // every thread is suspended
    PF_NotResponding = 1u << 4,   // main window is hung
    // terminating it brings the system down, or the session with everything in it (winlogon.exe)
    PF_Critical = 1u << 5,
    PF_Protected = 1u << 6,     // protected process (PP / PPL)
    PF_Efficiency = 1u << 7,    // efficiency mode (EcoQoS)
    PF_ServiceHost = 1u << 8,   // hosts one or more services
    PF_SameUser = 1u << 9,      // runs as the current user
    PF_SystemUser = 1u << 10,   // SYSTEM / LOCAL SERVICE / NETWORK SERVICE, known and not assumed
    PF_NoAccess = 1u << 11,     // could not be opened even for limited query
    PF_HasWindow = 1u << 12,    // owns a visible top-level window ("app")
    PF_Pseudo = 1u << 13,       // synthetic row (Idle, Interrupts)
    PF_Windows = 1u << 14,      // a part of Windows: its file lies where only Windows and administrators can put one
};

enum class ProcKind : u8 { App, Background, Windows };

enum class Arch : u8 { Unknown, X86, X64, Arm, Arm64 };
const wchar_t* archName(Arch a);

constexpr u32 kPidIdle = 0;
constexpr u32 kPidSystem = 4;
constexpr u32 kPidInterrupts = 0xFFFFFFF0;   // synthetic "Interrupts" row

// The names of the two processes that are known by their id, the same everywhere in this program:
// "System Idle Process" (which the kernel lists without a name) and "System". Empty for every other id.
std::wstring systemProcessName(u32 pid);

// Which process an action is meant for. Process ids are handed out again once a process has gone,
// and a list on screen can be seconds or minutes old: an id alone may by now belong to another
// program. `created` is the creation time the sample showed (ProcIdentity::createTime). With it,
// an action is carried out only if the process that has the id now is that same process; otherwise
// the answer is that it has exited. `created` 0 means "by number alone": for a number a person
// typed, where there was no sample to take the time from.
struct ProcRef {
    u32 pid = 0;
    u64 created = 0;
    ProcRef() = default;
    ProcRef(u32 pid, u64 created) : pid(pid), created(created) {}
    static ProcRef byNumber(u32 pid) { return ProcRef(pid, 0); }
    bool operator==(const ProcRef& other) const = default;
    u64 hash() const;
};
struct ProcRefHash {   // for std::unordered_map<ProcRef, ..., ProcRefHash>
    size_t operator()(const ProcRef& r) const { return static_cast<size_t>(r.hash()); }
};
// The same for a thread: its id, the process it belongs to, and when it was created.
struct ThreadRef {
    u32 tid = 0;
    u32 pid = 0;
    u64 created = 0;
};

// Facts that do not change over a process's lifetime. Shared between snapshots.
struct ProcIdentity {
    u32 pid = 0;
    // The number of the process that created it, as Windows recorded it; 0 when there was none. That
    // process may have gone since, and its number may belong to another one: to find the parent
    // itself use Snapshot::parentOf().
    u32 ppid = 0;
    u64 createTime = 0;   // FILETIME
    u32 session = 0;
    std::wstring name;   // image file name
    std::wstring path;   // full DOS path; empty if unknown, or if there is no program file
    std::wstring commandLine;
    std::wstring user;   // account name (without domain); empty while or when it is not known
    std::wstring domain;
    // The user was assumed from the program file: the process could not be asked. Something to show, as
    // assumed, and nothing to conclude from: it sets no flag (PF_SystemUser), and filters, groups and
    // badges have to leave it out.
    bool userInferred = false;
    std::wstring packageFullName;   // packaged apps only
    std::wstring protection;        // e.g. "PPL (WinTcb)"; empty when unprotected
    Integrity integrity = Integrity::Unknown;
    Arch arch = Arch::Unknown;
    u32 flags = 0;          // static subset of ProcFlag
    double firstSeen = 0;   // monotonic seconds when the sampler first saw it; 0 = present at startup

    ProcRef ref() const { return ProcRef(pid, createTime); }
};

struct ThreadRow {
    u32 tid = 0;
    u32 state = 0, waitReason = 0;
    i32 priority = 0, basePriority = 0;
    u64 kernelTime = 0, userTime = 0, createTime = 0;
    u64 startAddress = 0;
    u32 contextSwitches = 0;
    float cpu = 0;   // % of total CPU capacity over the last interval
    float contextSwitchesPerSec = 0;
};

struct ProcRow {
    // Never null in a Snapshot, in `procs` and `exited` alike: nobody who is given one has to check.
    std::shared_ptr<const ProcIdentity> id;
    u32 flags = 0;   // static + dynamic ProcFlag bits
    ProcKind kind = ProcKind::Background;

    float cpu = 0;   // % of total CPU capacity
    float cpuKernel = 0;
    u64 kernelTime = 0, userTime = 0;   // 100 ns
    u64 cycles = 0;

    u64 privateWs = 0;   // private working set ("Memory" in Task Manager)
    u64 workingSet = 0, peakWorkingSet = 0;
    u64 commit = 0, peakCommit = 0;   // private bytes
    u64 virtualSize = 0;
    u64 pagedPool = 0, nonPagedPool = 0;
    u32 pageFaults = 0;
    float pageFaultsPerSec = 0;
    float hardFaultsPerSec = 0;

    u64 ioReadBytes = 0, ioWriteBytes = 0, ioOtherBytes = 0;
    u64 ioReadOps = 0, ioWriteOps = 0, ioOtherOps = 0;
    float ioReadRate = 0, ioWriteRate = 0, ioOtherRate = 0;   // bytes per second

    u32 threads = 0, handles = 0, gdiObjects = 0, userObjects = 0;
    i32 basePriority = 0;
    u32 priorityClass = 0;   // *_PRIORITY_CLASS, 0 if unknown

    float gpu = 0;   // busiest GPU engine, %
    u64 gpuDedicated = 0, gpuShared = 0;

    // Filled only while an event-trace session is feeding the sampler (needs elevation).
    bool hasTraceIo = false;
    float netSendRate = 0, netRecvRate = 0;      // bytes per second
    float diskReadRate = 0, diskWriteRate = 0;   // bytes per second
    u64 netSent = 0, netRecv = 0;

    // Set on rows in Snapshot::exited when the exit status could be read.
    bool hasExitCode = false;
    u32 exitCode = 0;

    HWND mainWindow = nullptr;
    std::shared_ptr<const std::wstring> windowTitle;             // may be null
    std::shared_ptr<const std::vector<std::wstring>> services;   // may be null
    std::shared_ptr<const std::vector<ThreadRow>> threadRows;    // only for the detail pid

    u32 pid() const { return id->pid; }
    ProcRef ref() const { return id->ref(); }
    u64 cpuTime() const { return kernelTime + userTime; }
    float ioRate() const { return ioReadRate + ioWriteRate; }
    // A number that stands for ref(), for tables that need one to tell their rows apart. It is a hash:
    // two processes with the same id never share one, any two others do with a chance of one in
    // 2^64. Where the process itself has to be the right one, compare ref(), or key a map with it.
    u64 key() const { return ref().hash(); }
};

// The process figures of a sample added up.
struct ProcTotals {
    u32 processes = 0, threads = 0, handles = 0;
    // Load, the way Unix counts it: how many threads are running or waiting for a processor (this
    // program's own sampling thread left out), and that number smoothed over about a minute. On a
    // machine with N logical processors, a load above N means threads are queueing.
    u32 runnableThreads = 0;
    float loadAverage = 0;
    u64 compressed = 0;   // working set of the process that holds compressed memory
};

// Where the time of a sample went (milliseconds). Diagnostic; see `tw bench`.
struct SampleTiming {
    double query = 0;       // the kernel's process/thread list
    double system = 0;      // CPU, memory, disk, network, power
    double windows = 0;     // top-level window enumeration
    double processes = 0;   // per-process bookkeeping and queries
    double lookups = 0;     // bounded waits for the lookups lane (services, account names)
    double total = 0;
};

struct Snapshot {
    // false: the kernel gave no process list this time. Not "no processes": keep what is shown
    bool valid = true;
    u64 seq = 0;
    u64 time = 0;                  // FILETIME (UTC)
    double monotonic = 0;          // tw::monotonicSeconds() at capture
    double interval = 0;           // seconds since the previous snapshot (0 for the first)
    std::vector<ProcRow> procs;    // sorted by pid
    std::vector<ProcRow> exited;   // gone since the previous snapshot (last known values)
    ProcTotals totals;
    SystemStats sys;
    SampleTiming timing;
    u32 skipped = 0;   // samples that were lost since the previous snapshot, for want of memory

    const ProcRow* find(u32 pid) const;
    // The process that created `row`, if it is still there: not merely whichever process has its number now.
    const ProcRow* parentOf(const ProcRow& row) const;
};

// Which process a person means by what they typed is decided here, for the window and for tw alike.
//
// A process id: digits and nothing else, within 32 bits ("7zFM.exe" is a name; leading zeros do not count).
std::optional<u32> pidTyped(std::wstring_view text);
// Does a process of this name go by that? Without its ".exe" as well, and with * and ? in it: "notepad",
// "notepad.exe" and "note*" for notepad.exe. Nothing goes by an empty text.
bool nameTyped(const std::wstring& name, const std::wstring& typed);
// The processes that are meant, by one or the other; blanks around the text are ignored. A number is an id
// and nothing else, and rows that stand for no process have no name to be meant by. In the order of the
// sample; empty when there is none. They point into `snap`.
std::vector<const ProcRow*> resolveTargets(const Snapshot& snap, const std::wstring& typed);

// Where a sample comes from: everything the sampler asks about processes that have not been opened, and
// the clock. The sampler has one that asks this computer. A test hands it one of its own, and sees what
// becomes of a list it has made.
class SampleSource {
public:
    virtual ~SampleSource() = default;
    // Seconds on a clock that is never set. Rates are worked out by it.
    virtual double seconds() = 0;
    // The kernel's list of processes, in its long form (SystemExtendedProcessInformation) or its short one.
    // The names in it lie in `list`, of which `bytes` are the answer. False: it is not to be had.
    virtual bool processList(bool longForm, std::vector<u8>& list, size_t& bytes) = 0;
    // `interval`: seconds since the last time; 0: this is the first.
    virtual void systemFigures(SystemStats& stats, double interval) = 0;
    // Opens a process of the list, with PROCESS_QUERY_INFORMATION if it can be had (`full`), or else with
    // the limited right. Null: it may not be opened.
    virtual Handle openProcess(u32 pid, bool& full) = 0;
    // The program file the kernel has on record for a process that may not be opened, in the
    // kernel's own form. "" when it does not say.
    virtual std::wstring imageName(u32 pid) = 0;
    struct AppWindow {
        HWND window = nullptr;
        u32 pid = 0;
        std::wstring title;
        bool hung = false;
    };
    // The windows that stand for a program (see isAppWindow), topmost first.
    virtual void forEachAppWindow(const std::function<void(AppWindow&&)>& fn) = 0;
};

struct SamplerOptions {
    // Whether owners and hosted services are looked up, on a thread of their own. Without it their
    // columns stay blank, but for users whose name is known without asking.
    bool lookups = true;
    // Null: this computer. With another one, no question about a process goes to this computer, and
    // nothing is switched on in this one: `lookups` has to be false.
    std::shared_ptr<SampleSource> source = nullptr;
};

// Making a Sampler changes nothing in the process beyond what SystemSampler needs. When sampling
// begins (start(), or the first sample()) it switches the debug privilege on (acquireDebugPrivilege)
// and starts the lookups thread.
//
// A sample talks to the kernel and the window manager only: one query for the list of processes, a
// few for the system figures, a walk over the top-level windows, and up to four short questions to
// each process. It waits for one thing, the names of the owners of processes that have just
// started, and for that 40 ms at most (400 ms in the first sample, which asks about all of them).
//
// start() and stop() belong to one owner; everything else may be called from any thread, also while
// the sampler's own thread is running. Samples are taken one at a time.
class Sampler {
public:
    using Callback = std::function<void(std::shared_ptr<const Snapshot>)>;

    explicit Sampler(const SamplerOptions& options = {});
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    // Starts the background thread. The callback runs on that thread. Returns false when Windows
    // cannot provide a thread; the caller can then call sample() itself on a timer.
    bool start(Callback cb);
    void stop();

    // 0 pauses sampling. Anything else below kShortestIntervalMs counts as that: rates mean nothing over
    // less (see refreshNow), and samples back to back would leave the program no time for anything else.
    static constexpr u32 kShortestIntervalMs = 100;
    void setInterval(u32 ms);
    u32 interval() const;   // what is in force
    // A sample now. Rates need some time to mean anything: a sample less than a tenth of a second after
    // the last one repeats its rates.
    void refreshNow();
    void setDetailPid(u32 pid);   // collect per-thread rows for this process (0 = none)
    void setGpuEnabled(bool on);
    // Optional source of ETW-attributed I/O counters; called on the sampler thread each tick.
    void setTraceIoSource(std::function<bool(std::unordered_map<u32, TraceIo>&)> source);

    // Synchronous use (CLI): takes two samples `warmupMs` apart and returns the second. `slowFigures`:
    // also wait (four seconds at most) for what only a Windows component knows: Wi-Fi name and
    // signal, battery health. With GPU figures enabled that is waited for in any case.
    std::shared_ptr<const Snapshot> sampleOnce(u32 warmupMs = 500, bool slowFigures = false);
    // Synchronous use: one sample; rates are relative to the previous one. Never null; see
    // Snapshot::valid. With `mayWait` false it does not wait for owners' names, which then arrive with
    // a later sample: for a caller that must not be held up, such as a UI thread.
    std::shared_ptr<const Snapshot> sample(bool mayWait = true);
    SampleTiming lastTiming() const;   // of the most recent sample (the same as Snapshot::timing)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}   // namespace tw

#include "core/process_actions.h"
#include "core/process_launch.h"
#include "core/process_windows.h"
