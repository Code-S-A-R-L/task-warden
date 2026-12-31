// The sampler: one pass over the kernel's process list per sample, and what is known about each
// process carried from one sample to the next. This is the hot path of the whole program. A sample
// talks to the kernel and to the window manager and to nothing else; see tick() for the steps.
#include "core/process.h"

#include <appmodel.h>

#include <cassert>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <optional>
#include <utility>

#include "core/nt.h"
#include "core/process_facts.h"
#include "core/process_lookups.h"
#include "core/process_token.h"
#include "core/process_windows.h"
#include "core/resilience.h"

namespace tw {

namespace {
// Processor time is booked in steps of a clock tick (about 16 ms), so over a few milliseconds a rate
// says nothing: one tick booked in a 5 ms interval reads as several processors. A sample that
// comes this soon after the last one (a refresh right after an action) keeps the rates that were
// shown. Just under a tenth of a second, so that samples taken a tenth apart always have rates.
constexpr double kShortestRateSeconds = 0.09;
// How often the service map is fetched afresh.
constexpr double kServiceMapSeconds = 4.0;
// The two waits of a sample, both for the lookups lane, which answers within a millisecond or two when
// Windows is well. They are caps. The first sample waits longer because it asks about every process
// at once and is on screen before the next one.
constexpr u32 kOwnerWaitMs = 40;
constexpr u32 kFirstOwnerWaitMs = 400;
// How long a one-shot caller waits for the figures that need a Windows component.
constexpr u32 kSlowFiguresWaitMs = 4000;
// The load average is smoothed over a minute, as "load average" is defined.
constexpr double kLoadAverageSeconds = 60.0;
// After a failure outside a sample, before the sampler's thread carries on.
constexpr DWORD kAfterFailureMs = 1000;

// SYSTEM, LOCAL SERVICE, NETWORK SERVICE
bool isServiceAccountSid(const std::wstring& sid) {
    return sid == L"S-1-5-18" || sid == L"S-1-5-19" || sid == L"S-1-5-20";
}

// ---------------------------------------------------------------- arithmetic of a sample
// The rate of a counter that only grows. One that went back has been reset: no rate.
float perSecond(u64 now, u64 before, double seconds) {
    return now >= before ? static_cast<float>(static_cast<double>(now - before) / seconds) : 0.f;
}
// The same for the kernel's 32-bit counters, which wrap.
float perSecond32(u32 now, u32 before, double seconds) {
    return static_cast<float>(static_cast<double>(now - before) / seconds);
}
// Processor time (100 ns units) as a part of what all processors could have given.
float cpuPercent(u64 now, u64 before, double seconds, u32 processors) {
    if (now < before) return 0.f;
    return static_cast<float>(
        std::min(100.0, 100.0 * static_cast<double>(now - before) / (seconds * 1e7 * processors)));
}

// The states in which a thread has a processor or wants one now.
bool wantsProcessor(const nt::SystemThreadInfo& t) {
    return t.ThreadState == nt::ThreadStateRunning || t.ThreadState == nt::ThreadStateReady ||
           t.ThreadState == nt::ThreadStateStandby || t.ThreadState == nt::ThreadStateDeferredReady;
}
bool isSuspended(const nt::SystemThreadInfo& t) {
    return t.ThreadState == nt::ThreadStateWaiting && t.WaitReason == nt::WaitReasonSuspended;
}

// Recent Windows builds leave thread start addresses out of the system-wide process list for
// callers without the debug privilege. The thread itself still answers.
u64 queryThreadStart(u32 tid) {
    const Handle thread(OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid));
    PVOID address = nullptr;
    if (!thread || !nt::ok(nt::NtQueryInformationThread(thread.get(), nt::ThreadQuerySetWin32StartAddress, &address,
                                                        sizeof(address), nullptr)))
        return 0;
    return static_cast<u64>(reinterpret_cast<ULONG_PTR>(address));
}

// The computer this program runs on.
class ThisComputer final : public SampleSource {
public:
    explicit ThisComputer(SystemSampler& figures) : figures_(figures) {}

    double seconds() override { return monotonicSeconds(); }
    bool processList(bool longForm, std::vector<u8>& list, size_t& bytes) override {
        return nt::ok(nt::querySystemInfo(
            longForm ? nt::SystemExtendedProcessInformation : nt::SystemProcessInformation, list, &bytes));
    }
    void systemFigures(SystemStats& stats, double interval) override { figures_.sample(stats, interval); }
    Handle openProcess(u32 pid, bool& full) override {
        Handle h(OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid));
        full = static_cast<bool>(h);
        if (!h) h.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        return h;
    }
    std::wstring imageName(u32 pid) override {
        std::wstring name;
        facts::imageNameById(pid, name);
        return name;
    }
    void forEachAppWindow(const std::function<void(AppWindow&&)>& fn) override {
        forEachTopWindow([&fn](HWND hwnd) {
            AppWindow w;
            if (!isAppWindow(hwnd, &w.title, &w.pid)) return true;
            w.window = hwnd;
            w.hung = IsHungAppWindow(hwnd) != 0;
            fn(std::move(w));
            return true;
        });
    }

private:
    SystemSampler& figures_;
};

void copyCounters(ProcRow& row, const nt::SystemProcessInfo& p) {
    row.kernelTime = static_cast<u64>(p.KernelTime.QuadPart);
    row.userTime = static_cast<u64>(p.UserTime.QuadPart);
    row.cycles = p.CycleTime;
    row.privateWs = static_cast<u64>(p.WorkingSetPrivateSize.QuadPart);
    row.workingSet = p.WorkingSetSize;
    row.peakWorkingSet = p.PeakWorkingSetSize;
    row.commit = p.PrivatePageCount;
    row.peakCommit = p.PeakPagefileUsage;
    row.virtualSize = p.VirtualSize;
    row.pagedPool = p.QuotaPagedPoolUsage;
    row.nonPagedPool = p.QuotaNonPagedPoolUsage;
    row.pageFaults = p.PageFaultCount;
    row.ioReadBytes = static_cast<u64>(p.ReadTransferCount.QuadPart);
    row.ioWriteBytes = static_cast<u64>(p.WriteTransferCount.QuadPart);
    row.ioOtherBytes = static_cast<u64>(p.OtherTransferCount.QuadPart);
    row.ioReadOps = static_cast<u64>(p.ReadOperationCount.QuadPart);
    row.ioWriteOps = static_cast<u64>(p.WriteOperationCount.QuadPart);
    row.ioOtherOps = static_cast<u64>(p.OtherOperationCount.QuadPart);
    row.threads = p.NumberOfThreads;
    row.handles = p.HandleCount;
    row.basePriority = p.BasePriority;
}
}   // namespace

struct Sampler::Impl {
    // Where the counters of a process stood when its rates were last worked out, and when that was.
    // Each process has its own: whatever happens to a sample half way through, the next one divides
    // each difference by the time it really took.
    struct Baseline {
        double at = 0;   // 0: none yet
        u64 kernel = 0, user = 0, read = 0, written = 0, other = 0;
        u32 faults = 0, hardFaults = 0;
        TraceIo trace;
    };
    // The same for one thread of the process in the detail pane. Thread ids are handed out again
    // too: `createTime` says whether this is still the thread it was.
    struct ThreadPast {
        u64 createTime = 0, cpuTime = 0, startAddress = 0;
        u32 contextSwitches = 0;
        double at = 0;
        float cpu = 0, contextSwitchesPerSec = 0;
    };
    // What is kept about a process between samples.
    struct State {
        std::shared_ptr<const ProcIdentity> id;
        Handle handle;                                // null when the process may not be opened
        bool fullQuery = false;                       // opened with PROCESS_QUERY_INFORMATION
        bool reopen = false;                          // the handle was given up while sampling was paused
        bool compressionStore = false;                // the process that holds compressed memory
        ProcKind windowless = ProcKind::Background;   // which group it is in while it has no window
        u64 round = 0;                                // the last one it was seen in
        Baseline base;
        std::unordered_map<u32, ThreadPast> threads;   // by thread id; only for the process in the detail pane
        ProcRow last;
    };
    struct Window {
        HWND hwnd = nullptr;
        std::wstring title;
        bool hung = false;
    };
    // One sample while it is being put together.
    struct Tick {
        Snapshot* snap = nullptr;
        double now = 0;
        bool first = false;   // there has been no complete sample yet
        bool haveTrace = false;
        u32 detailPid = 0;
        u32 threads = 0, handles = 0, runnable = 0;
        SampleTiming timing;
    };

    // ---- the sampler's thread
    std::thread thread;
    std::mutex mu;   // guards running, wake, cb and traceSource
    std::condition_variable cv;
    bool running = false, wake = false;
    std::atomic<u32> intervalMs{1000};
    std::atomic<u32> detailPid{0};
    Callback cb;
    std::function<bool(std::unordered_map<u32, TraceIo>&)> traceSource;

    // ---- one sample at a time: everything below belongs to whoever holds this
    std::mutex tickMu;
    SystemSampler sys;
    const bool ownComputer;   // `source` is this computer
    const std::shared_ptr<SampleSource> source;
    double sysAt = 0;       // when it was last asked for the system's figures
    std::vector<u8> list;   // the kernel's process list
    size_t listBytes = 0;
    bool listExtended = false;   // it came with the long form of the thread entries
    bool longFormWorks = true;   // ... which this Windows has in the layout we know
    u64 seq = 0;                 // samples completed
    u64 round = 0;               // samples begun
    u32 skipped = 0;             // samples lost since the last complete one
    std::shared_ptr<const Snapshot> previous;
    double loadAverage = 0;   // see ProcTotals::loadAverage
    u32 processors = 1;       // active logical processors
    std::unordered_map<u32, State> states;
    std::vector<ProcRow> gone;   // ended since the last complete sample
    std::unordered_map<u32, TraceIo> traceIo;
    std::unordered_map<u32, Window> windows;
    SampleTiming timing;

    // ---- the lookups lane: what it is to be asked, and what it has answered
    const bool wantLane;
    bool prepared = false;
    LookupLane lane;
    double servicesDue = 0;
    std::vector<LookupLane::OwnerQuestion> questions;
    LookupLane::Answers answers;
    std::shared_ptr<const LookupLane::ServiceMap> services;
    std::unordered_map<std::wstring, std::pair<std::wstring, std::wstring>> accounts;   // SID as text -> (user, domain)

    std::shared_ptr<const ProcIdentity> interruptsId;
    std::wstring ownSid;
    DWORD ownSession = 0;

    explicit Impl(const SamplerOptions& options)
        : ownComputer(!options.source), source(options.source ? options.source : std::make_shared<ThisComputer>(sys)),
          wantLane(options.lookups) {
        assert((ownComputer || !wantLane) && "the lane asks this computer who owns a process");
        ownSid = ownUserSid();
        ProcessIdToSessionId(GetCurrentProcessId(), &ownSession);
        processors = std::max<u32>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        auto id = std::make_shared<ProcIdentity>();
        id->pid = kPidInterrupts;
        id->name = L"Interrupts";
        id->user = L"SYSTEM";
        id->domain = L"NT AUTHORITY";
        id->commandLine = L"Hardware interrupts and deferred procedure calls";
        id->flags = PF_Pseudo | PF_Windows | PF_SystemUser | PF_Critical;
        interruptsId = std::move(id);
    }

    // What a sampler needs from Windows besides the kernel's lists. Done once, when sampling begins and
    // not when the object is made. The lane fetches the service map as soon as it runs, in
    // parallel with the first sample.
    void prepare() {
        if (prepared) return;
        if (ownComputer) {
            // without it other users' processes keep their secrets; only administrators have it
            acquireDebugPrivilege();
            if (wantLane) lane.start();   // (when there is no thread to be had, owners and services stay blank)
        }
        prepared = true;
    }

    // From the start of the kernel's list of this sample.
    nt::ProcessWalk walkList() const {
        return nt::ProcessWalk(list.data(), listBytes,
                               listExtended ? nt::SystemExtendedProcessInformation : nt::SystemProcessInformation);
    }

    // ================================================================ who a process is
    // Opens the process the kernel listed. Its number may have gone to another process since the
    // list was made: a handle to that one is worse than none.
    void openListed(State& s, u32 pid, u64 createTime) const {
        s.reopen = false;
        s.handle = source->openProcess(pid, s.fullQuery);
        if (s.handle && facts::creationTime(s.handle.get()) != createTime) s.handle.reset();
    }

    // The owner, as far as the token tells it. The flags follow from the SID alone. The account name is
    // known when this SID was seen before; otherwise the SID is returned, for the lane to look up.
    std::vector<u8> readUser(ProcIdentity& id, HANDLE token, RunsAs& kind) {
        const UserOfToken user(token);
        kind = facts::runsAs(user);
        const std::wstring sid = user.text();
        if (sid.empty()) return {};
        if (sid == ownSid) id.flags |= PF_SameUser;
        if (isServiceAccountSid(sid)) id.flags |= PF_SystemUser;
        if (const auto known = accounts.find(sid); known != accounts.end()) {
            id.user = known->second.first;
            id.domain = known->second.second;
            return {};
        }
        const u8* bytes = static_cast<const u8*>(user.get());
        return std::vector<u8>(bytes, bytes + GetLengthSid(user.get()));
    }

    // Everything about a process that its handle and token can say. Returns the SID of its owner when
    // that still needs a name.
    std::vector<u8> readFromHandle(ProcIdentity& id, HANDLE process, RunsAs& user) {
        std::vector<u8> unnamed;
        id.path = processImagePath(process);
        id.commandLine = facts::commandLineOf(process);
        Handle token;
        if (OpenProcessToken(process, TOKEN_QUERY, token.put())) {
            unnamed = readUser(id, token.get(), user);
            TOKEN_ELEVATION elevation{};
            DWORD len = 0;
            if (GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &len) &&
                elevation.TokenIsElevated)
                id.flags |= PF_Elevated;
            id.integrity = tokenIntegrity(token.get());
        }
        bool wow64 = false;
        id.arch = facts::architectureOf(process, wow64);
        if (wow64) id.flags |= PF_Wow64;
        UINT32 chars = 0;
        if (GetPackageFullName(process, &chars, nullptr) == ERROR_INSUFFICIENT_BUFFER && chars > 1) {
            std::wstring package(chars, L'\0');
            if (GetPackageFullName(process, &chars, package.data()) == ERROR_SUCCESS) {
                package.resize(wcsnlen(package.c_str(), package.size()));
                id.packageFullName = std::move(package);
                id.flags |= PF_Packaged;
            }
        }
        id.protection = facts::protectionOf(process);
        if (!id.protection.empty()) id.flags |= PF_Protected;
        return unnamed;
    }

    struct NewProcess {
        std::shared_ptr<ProcIdentity> id;
        LookupLane::OwnerQuestion owner;   // worth asking when the identity has no user
    };
    NewProcess identify(const nt::SystemProcessInfo& p, std::wstring_view image, State& s, bool first) {
        NewProcess found{std::make_shared<ProcIdentity>(), {}};
        ProcIdentity& id = *found.id;
        id.pid = facts::idOf(p.UniqueProcessId);
        id.ppid = facts::idOf(p.InheritedFromUniqueProcessId);
        id.createTime = static_cast<u64>(p.CreateTime.QuadPart);
        id.session = p.SessionId;
        id.firstSeen = first ? 0.0 : source->seconds();
        id.name = systemProcessName(id.pid);
        if (id.name.empty()) id.name = !image.empty() ? std::wstring(image) : format(L"Process %u", id.pid);

        if (id.pid == kPidIdle || id.pid == kPidSystem) {
            id.flags |= PF_Windows | PF_Critical | PF_SystemUser | (id.pid == kPidIdle ? PF_Pseudo : 0);
            id.user = L"SYSTEM";
            id.domain = L"NT AUTHORITY";
            id.integrity = Integrity::System;
            if (id.pid == kPidSystem) id.path = windowsDir() + L"\\System32\\ntoskrnl.exe";
            s.windowless = ProcKind::Windows;
            return found;
        }

        openListed(s, id.pid, id.createTime);
        const VitalMark mark = facts::vitalMark(s.handle.get());
        RunsAs user = RunsAs::NotKnown;
        if (s.handle) {
            found.owner.sid = readFromHandle(id, s.handle.get(), user);
        } else {
            id.flags |= PF_NoAccess;
        }
        if (id.path.empty()) {
            // By number, which needs no access - and may name another process by now. The list and
            // this answer come from the same record of the kernel: the file names have to agree.
            const std::wstring ntName = source->imageName(id.pid);
            if (facts::isKernelProcess(id.name, id.session, ntName)) {
                id.flags |= PF_Critical | PF_Windows | PF_SystemUser;
                id.user = L"SYSTEM";
                id.domain = L"NT AUTHORITY";
                s.compressionStore = facts::isCompressionStoreName(id.name);
            } else if (ntName.find(L'\\') != std::wstring::npos && equalsI(baseName(ntName), id.name)) {
                id.path = ntPathToDos(ntName);
            }
        }

        // What its file says of a process counts only where Windows runs that program (core/process_vital.h):
        // elsewhere it is no more vital than any other, and its owner is not assumed.
        const facts::CoreProgram* core = facts::coreProgram(id.path);
        const bool inItsPlace = core && facts::isInItsPlace(*core, walkList(), p, image);
        if (isVitalProcess(mark, core ? core->vital : VitalFile::None, user, inItsPlace)) id.flags |= PF_Critical;
        if (!inItsPlace) core = nullptr;
        if (facts::isWindowsFile(id.path)) id.flags |= PF_Windows;
        // The Settings app and the packaged parts of the shell are Windows' own, but apps to the user.
        if ((id.flags & PF_Windows) && !containsI(id.path, L"\\SystemApps\\") &&
            !containsI(id.path, L"\\ImmersiveControlPanel\\"))
            s.windowless = ProcKind::Windows;

        found.owner.pid = id.pid;
        found.owner.session = id.session;
        found.owner.createTime = id.createTime;
        found.owner.core = core;
        return found;
    }

    // Identities that earlier snapshots hold are never changed: a new one takes their place.
    void applyOwner(const LookupLane::OwnerAnswer& a, Snapshot* snap) {
        if (!a.sid.empty()) accounts[a.sid] = {a.user, a.domain};
        const auto it = states.find(a.pid);
        if (it == states.end() || it->second.id->createTime != a.createTime) return;
        State& s = it->second;
        const u32 flags = a.systemAccount ? PF_SystemUser : 0u;
        auto id = std::make_shared<ProcIdentity>(*s.id);
        id->user = a.user;
        id->domain = a.domain;
        id->userInferred = a.inferred;
        id->flags |= flags;
        s.id = s.last.id = id;
        s.last.flags |= flags;
        if (!snap) return;
        const auto row =
            std::find_if(snap->procs.begin(), snap->procs.end(), [&](const ProcRow& r) { return r.id->pid == a.pid; });
        if (row == snap->procs.end()) return;
        row->id = id;
        row->flags |= flags;
    }
    // Takes the lane's answers in. Each is dropped only once it has been used: a question is asked once.
    void takeAnswers(Snapshot* snap) {
        lane.take(answers);
        while (!answers.owners.empty()) {
            applyOwner(answers.owners.back(), snap);
            answers.owners.pop_back();
        }
    }

    // ================================================================ one row
    State& stateOf(Tick& t, const nt::SystemProcessInfo& p, std::wstring_view image) {
        const u32 pid = facts::idOf(p.UniqueProcessId);
        const u64 createTime = static_cast<u64>(p.CreateTime.QuadPart);
        auto it = states.find(pid);
        if (it != states.end() && it->second.id->createTime != createTime) {   // the number has been handed out again
            retire(it->second);
            states.erase(it);
            it = states.end();
        }
        if (it == states.end()) {
            State s;
            NewProcess found = identify(p, image, s, t.first);
            s.id = s.last.id = std::move(found.id);
            s.last.flags = s.id->flags;
            if (s.id->user.empty() && lane.running()) questions.push_back(std::move(found.owner));
            it = states.emplace(pid, std::move(s)).first;
        } else if (it->second.reopen) {
            openListed(it->second, pid, createTime);
        }
        it->second.round = round;
        return it->second;
    }

    void rates(ProcRow& row, State& s, const nt::SystemProcessInfo& p, const TraceIo* trace, double now) const {
        Baseline& b = s.base;
        const double seconds = now - b.at;
        if (b.at > 0 && seconds < kShortestRateSeconds) {
            row.cpu = s.last.cpu;
            row.cpuKernel = s.last.cpuKernel;
            row.ioReadRate = s.last.ioReadRate;
            row.ioWriteRate = s.last.ioWriteRate;
            row.ioOtherRate = s.last.ioOtherRate;
            row.pageFaultsPerSec = s.last.pageFaultsPerSec;
            row.hardFaultsPerSec = s.last.hardFaultsPerSec;
            row.netSendRate = s.last.netSendRate;
            row.netRecvRate = s.last.netRecvRate;
            row.diskReadRate = s.last.diskReadRate;
            row.diskWriteRate = s.last.diskWriteRate;
            return;
        }
        if (b.at > 0) {
            row.cpuKernel = cpuPercent(row.kernelTime, b.kernel, seconds, processors);
            row.cpu = std::min(100.f, row.cpuKernel + cpuPercent(row.userTime, b.user, seconds, processors));
            row.ioReadRate = perSecond(row.ioReadBytes, b.read, seconds);
            row.ioWriteRate = perSecond(row.ioWriteBytes, b.written, seconds);
            row.ioOtherRate = perSecond(row.ioOtherBytes, b.other, seconds);
            row.pageFaultsPerSec = perSecond32(row.pageFaults, b.faults, seconds);
            row.hardFaultsPerSec = perSecond32(p.HardFaultCount, b.hardFaults, seconds);
            if (trace) {
                row.netSendRate = perSecond(trace->netSent, b.trace.netSent, seconds);
                row.netRecvRate = perSecond(trace->netRecv, b.trace.netRecv, seconds);
                row.diskReadRate = perSecond(trace->diskRead, b.trace.diskRead, seconds);
                row.diskWriteRate = perSecond(trace->diskWritten, b.trace.diskWritten, seconds);
            }
        }
        b.at = now;
        b.kernel = row.kernelTime;
        b.user = row.userTime;
        b.read = row.ioReadBytes;
        b.written = row.ioWriteBytes;
        b.other = row.ioOtherBytes;
        b.faults = row.pageFaults;
        b.hardFaults = p.HardFaultCount;
        if (trace) b.trace = *trace;
    }

    ThreadRow threadRow(const nt::SystemThreadInfo& t, const nt::SystemExtendedThreadInfo* extended, State& s,
                        ThreadPast& past, double now) const {
        ThreadRow row;
        row.tid = facts::idOf(t.Client.UniqueThread);
        row.state = t.ThreadState;
        row.waitReason = t.WaitReason;
        row.priority = t.Priority;
        row.basePriority = t.BasePriority;
        row.kernelTime = static_cast<u64>(t.KernelTime.QuadPart);
        row.userTime = static_cast<u64>(t.UserTime.QuadPart);
        row.createTime = static_cast<u64>(t.CreateTime.QuadPart);
        row.contextSwitches = t.ContextSwitches;

        const auto known = s.threads.find(row.tid);
        const bool same = known != s.threads.end() && known->second.createTime == row.createTime;
        if (same) past = known->second;
        const void* listed = extended && extended->Win32StartAddress ? extended->Win32StartAddress : t.StartAddress;
        if (listed) past.startAddress = static_cast<u64>(reinterpret_cast<ULONG_PTR>(listed));
        // once: a start address never changes, and a refusal is kept too
        else if (!same)
            past.startAddress = queryThreadStart(row.tid);
        row.startAddress = past.startAddress;

        const u64 cpuTime = row.kernelTime + row.userTime;
        const double seconds = now - past.at;
        if (!same || seconds >= kShortestRateSeconds) {
            if (same) {
                past.cpu = cpuPercent(cpuTime, past.cpuTime, seconds, processors);
                past.contextSwitchesPerSec = perSecond32(row.contextSwitches, past.contextSwitches, seconds);
            }
            past.createTime = row.createTime;
            past.cpuTime = cpuTime;
            past.contextSwitches = row.contextSwitches;
            past.at = now;
        }
        row.cpu = past.cpu;
        row.contextSwitchesPerSec = past.contextSwitchesPerSec;
        return row;
    }

    // Whether the process is suspended as a whole, how many of its threads want a processor, and full
    // rows for the threads of the process in the detail pane.
    void addThreads(Tick& t, const nt::ProcessWalk& walk, State& s, ProcRow& row) {
        const u32 pid = row.id->pid;
        const bool idle = pid == kPidIdle;
        const size_t count = walk.threadCount();
        bool allSuspended = count > 0 && !idle;
        for (size_t i = 0; i < count; ++i) {
            const nt::SystemThreadInfo& listed = *walk.thread(i);
            if (allSuspended && !isSuspended(listed)) allSuspended = false;
            if (!idle && wantsProcessor(listed)) ++t.runnable;
        }
        if (allSuspended) row.flags |= PF_Suspended;

        if (!pid || pid != t.detailPid) {
            if (!s.threads.empty()) s.threads.clear();
            return;
        }
        auto rows = std::make_shared<std::vector<ThreadRow>>();
        rows->reserve(count);
        std::unordered_map<u32, ThreadPast> past;
        past.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            ThreadPast p;
            rows->push_back(threadRow(*walk.thread(i), walk.extendedThread(i), s, p, t.now));
            past[rows->back().tid] = p;
        }
        s.threads.swap(past);
        row.threadRows = std::move(rows);
    }

    // What only the process itself can say, and may change from one moment to the next.
    void askProcess(const State& s, ProcRow& row) const {
        if (!s.handle) return;
        row.priorityClass = GetPriorityClass(s.handle.get());
        PROCESS_POWER_THROTTLING_STATE throttling{};
        throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        if (GetProcessInformation(s.handle.get(), ProcessPowerThrottling, &throttling, sizeof(throttling)) &&
            (throttling.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED))
            row.flags |= PF_Efficiency;
        if (s.fullQuery && s.id->session == ownSession) {
            row.gdiObjects = GetGuiResources(s.handle.get(), GR_GDIOBJECTS);
            row.userObjects = GetGuiResources(s.handle.get(), GR_USEROBJECTS);
        }
    }

    // Services are attached in two places: while a row is made, and - in the first sample, which does
    // not have the map yet - at the end.
    static void attachServices(ProcRow& row, const LookupLane::ServiceMap& map) {
        const auto hosted = map.find(row.id->pid);
        if (hosted == map.end()) return;
        row.services = hosted->second;
        row.flags |= PF_ServiceHost;
    }

    // What others know about the process: the window list, the service map, the GPU counters.
    void joinOthers(ProcRow& row, const State& s) const {
        const u32 pid = row.id->pid;
        if (const auto w = windows.find(pid); w != windows.end()) {
            row.flags |= PF_HasWindow;
            row.mainWindow = w->second.hwnd;
            if (w->second.hung) row.flags |= PF_NotResponding;
            if (s.last.windowTitle && *s.last.windowTitle == w->second.title)
                row.windowTitle = s.last.windowTitle;
            else
                row.windowTitle = std::make_shared<const std::wstring>(w->second.title);
        }
        if (services) attachServices(row, *services);
        const auto& gpus = sys.processGpu();
        if (const auto gpu = gpus.find(pid); gpu != gpus.end()) {
            row.gpu = gpu->second.usage;
            row.gpuDedicated = gpu->second.dedicated;
            row.gpuShared = gpu->second.shared;
        }
    }

    void addRow(Tick& t, const nt::ProcessWalk& walk, const nt::SystemProcessInfo& p) {
        State& s = stateOf(t, p, walk.imageName());
        ProcRow row;
        row.id = s.id;
        assert(row.id && "every row of a snapshot says whose it is");
        row.flags = s.id->flags;
        copyCounters(row, p);
        const TraceIo* trace = nullptr;
        if (t.haveTrace) {
            row.hasTraceIo = true;
            // The trace hears of a new process up to a second late: until then the totals under its id
            // may be those of the process that had the id before.
            const auto io = traceIo.find(row.id->pid);
            if (io != traceIo.end() && (!io->second.started || sameStart(io->second.started, row.id->createTime))) {
                trace = &io->second;
                row.netSent = trace->netSent;
                row.netRecv = trace->netRecv;
            }
        }
        rates(row, s, p, trace, t.now);
        addThreads(t, walk, s, row);
        askProcess(s, row);
        joinOthers(row, s);
        row.kind = (row.flags & PF_HasWindow) ? ProcKind::App : s.windowless;
        t.threads += row.threads;
        t.handles += row.handles;
        if (s.compressionStore) t.snap->totals.compressed = row.workingSet;
        s.last = row;
        t.snap->procs.push_back(std::move(row));
    }

    // ================================================================ processes that end
    // The last known row of a process that is no longer in the kernel's list, with its exit code when
    // our handle allows. (The code alone does not say that it has ended: 259 means "still running",
    // and is a code like any other.)
    void retire(State& s) {
        gone.emplace_back();   // first: when there is no memory for it, nothing has changed
        ProcRow& row = gone.back();
        row = std::move(s.last);
        FILETIME created{}, exited{}, kernel{}, user{};
        DWORD code = 0;
        if (s.handle && GetProcessTimes(s.handle.get(), &created, &exited, &kernel, &user) && fileTimeToU64(exited) &&
            GetExitCodeProcess(s.handle.get(), &code)) {
            row.hasExitCode = true;
            row.exitCode = code;
        }
    }

    // A handle keeps a process that has ended in the kernel's memory, with its number. A running
    // sampler notices the end and lets go; a paused one would hold every process that ends
    // meanwhile. So it holds none while it is paused. (The exit codes of processes that end during
    // the pause are lost with them.)
    void releaseHandles() {
        for (auto& [pid, s] : states) {
            if (!s.handle) continue;
            s.handle.reset();
            s.reopen = true;
        }
    }

    // ================================================================ one sample
    bool readList() {
        listExtended = longFormWorks && source->processList(true, list, listBytes);
        return listExtended || source->processList(false, list, listBytes);
    }

    void sampleSystem(Tick& t) {
        if (previous && t.now - sysAt < kShortestRateSeconds) {   // too soon for rates here, too
            t.snap->sys = previous->sys;
            return;
        }
        source->systemFigures(t.snap->sys, sysAt > 0 ? t.now - sysAt : 0);
        sysAt = t.now;
        // (A virtual machine can be given more processors while it runs.)
        if (const size_t cores = t.snap->sys.cpu.coreUsage.size()) processors = static_cast<u32>(cores);
    }

    // The windows of the user's desktop, by the program behind them. Windows lists them topmost
    // first: the first one of a program is the one that was used last.
    void refreshWindows() {
        windows.clear();
        source->forEachAppWindow([this](SampleSource::AppWindow&& listed) {
            Window& w = windows[listed.pid];
            if (!w.hwnd) {
                w.hwnd = listed.window;
                w.title = std::move(listed.title);
            }
            w.hung = w.hung || listed.hung;
        });
    }

    // Picks up what the lane has answered since the last sample, and asks for a fresh service map now and then.
    void collectLookups(double now) {
        if (!lane.running()) return;
        if (now >= servicesDue) {
            if (servicesDue > 0) lane.askServices();   // (the first map is fetched without being asked for)
            servicesDue = now + kServiceMapSeconds;
        }
        takeAnswers(nullptr);
        services = answers.services;
    }

    // Asks who owns the processes that appeared in this sample. The answers normally come at once, so
    // wait for them, up to a cap, to show them straight away. If the security authority is slow the
    // names arrive with a later sample.
    void askOwners(Tick& t, bool mayWait) {
        const bool firstMap = t.first && !services;
        if (!lane.running() || (questions.empty() && !firstMap)) return;
        if (!questions.empty()) lane.askOwners(std::move(questions));
        if (!mayWait) return;
        lane.waitForAnswers(t.first ? kFirstOwnerWaitMs : kOwnerWaitMs, firstMap);
        takeAnswers(t.snap);
        if (firstMap && answers.services) {
            services = answers.services;
            for (ProcRow& row : t.snap->procs) {
                attachServices(row, *services);
                const auto known = states.find(row.id->pid);
                if (known == states.end() || !row.services) continue;
                known->second.last.services = row.services;
                known->second.last.flags |= PF_ServiceHost;
            }
        }
    }

    // Time spent in interrupt handlers and deferred procedure calls is charged to no process: it gets a row of its own.
    void addInterrupts(Snapshot& snap) const {
        ProcRow row;
        row.id = interruptsId;
        row.flags = interruptsId->flags;
        row.kind = ProcKind::Windows;
        row.cpu = row.cpuKernel = snap.sys.cpu.dpcPct + snap.sys.cpu.interruptPct;
        snap.procs.push_back(std::move(row));
    }

    void addTotals(const Tick& t, double interval) {
        ProcTotals& totals = t.snap->totals;
        totals.processes = static_cast<u32>(t.snap->procs.size()) - 1;   // without the row for interrupts
        totals.threads = t.threads;
        totals.handles = t.handles;
        totals.runnableThreads = t.runnable > 0 ? t.runnable - 1 : 0;   // without the thread taking this sample
        const double keep = interval > 0 ? std::exp(-interval / kLoadAverageSeconds) : 0.0;
        totals.loadAverage = static_cast<float>(t.first ? totals.runnableThreads
                                                        : loadAverage * keep + totals.runnableThreads * (1.0 - keep));
    }

    // One sample, or nothing when the kernel gave no list. Whatever fails on the way - it can only be
    // memory - leaves no trace in the next sample: rates have a time of their own per process, ends
    // are kept until a sample carries them, and what follows from a complete sample is changed at the
    // very end, where nothing fails. `mayWait`: whether it may wait for the lookups lane at all.
    std::shared_ptr<const Snapshot> tick(bool mayWait) {
        prepare();
        const auto ms = [](double from, double to) {
            return (to - from) * 1e3;
        };
        const double began = monotonicSeconds();
        if (!readList()) {
            ++skipped;
            return nullptr;
        }
        const double haveList = monotonicSeconds();
        auto snap = std::make_shared<Snapshot>();
        Tick t;
        t.snap = snap.get();
        t.now = source->seconds();
        t.first = !previous;
        t.detailPid = detailPid.load();
        t.timing.query = ms(began, haveList);
        ++round;
        snap->time = nowFileTime();
        snap->monotonic = t.now;
        snap->interval = previous ? t.now - previous->monotonic : 0;

        sampleSystem(t);
        const double afterSystem = monotonicSeconds();
        t.timing.system = ms(haveList, afterSystem);
        refreshWindows();
        const double afterWindows = monotonicSeconds();
        t.timing.windows = ms(afterSystem, afterWindows);
        collectLookups(t.now);
        const double afterLookups = monotonicSeconds();
        t.timing.lookups = ms(afterWindows, afterLookups);
        {
            std::function<bool(std::unordered_map<u32, TraceIo>&)> trace;
            {
                std::lock_guard lk(mu);
                trace = traceSource;
            }
            t.haveTrace = trace && trace(traceIo);
        }

        snap->procs.reserve(states.size() + 16);
        nt::ProcessWalk walk = walkList();
        while (const nt::SystemProcessInfo* p = walk.next())
            addRow(t, walk, *p);
        if (walk.damaged()) {   // half a list would make the other half look ended
            // (the next sample asks for the short form, the one Microsoft's headers describe)
            if (listExtended) longFormWorks = false;
            ++skipped;
            return nullptr;
        }
        const double afterRows = monotonicSeconds();
        t.timing.processes = ms(afterLookups, afterRows);
        askOwners(t, mayWait);
        t.timing.lookups += ms(afterRows, monotonicSeconds());

        addInterrupts(*snap);
        for (auto it = states.begin(); it != states.end();) {
            if (it->second.round == round) {
                ++it;
                continue;
            }
            retire(it->second);
            it = states.erase(it);
        }
        std::sort(snap->procs.begin(), snap->procs.end(),
                  [](const ProcRow& a, const ProcRow& b) { return a.id->pid < b.id->pid; });
        addTotals(t, snap->interval);

        // Complete.
        snap->exited.swap(gone);
        gone.clear();
        snap->seq = ++seq;
        snap->skipped = std::exchange(skipped, 0u);
        t.timing.total = ms(began, monotonicSeconds());
        snap->timing = timing = t.timing;
        loadAverage = snap->totals.loadAverage;
        previous = snap;
        return snap;
    }

    // ================================================================ the sampler's thread
    // A sample that fails is skipped and counted (Snapshot::skipped); so is a listener that fails. The
    // next one may find the memory it needs.
    void sampleAndDeliver() {
        std::shared_ptr<const Snapshot> snap;
        try {
            std::lock_guard lk(tickMu);
            snap = tick(true);
        } catch (...) {
            std::lock_guard lk(tickMu);
            ++skipped;
        }
        if (!snap) return;
        Callback listener;
        {
            std::lock_guard lk(mu);
            listener = cb;
        }
        if (listener) listener(std::move(snap));
    }

    void loop() {
        std::optional<WindowDesktopScope> desktop;   // only differs from our own desktop on the rescue screen
        auto next = std::chrono::steady_clock::now();
        for (;;) {
            {
                std::lock_guard lk(mu);
                if (!running) break;
            }
            if (!desktop || !desktop->current()) {
                desktop.reset();
                desktop.emplace();
            }
            try {
                sampleAndDeliver();
            } catch (...) {
                std::lock_guard lk(tickMu);
                ++skipped;
            }
            heartbeat();   // (a sample is done: this thread is not caught in a loop)
            if (intervalMs.load() == 0) {
                std::lock_guard lk(tickMu);
                releaseHandles();
            }

            std::unique_lock lk(mu);
            const u32 interval = intervalMs.load();
            if (interval == 0) {
                cv.wait(lk, [&] { return !running || wake || intervalMs.load() != 0; });
                next = std::chrono::steady_clock::now();
            } else {
                next += std::chrono::milliseconds(interval);
                next = std::max(next, std::chrono::steady_clock::now());   // fell behind: do not burst
                cv.wait_until(lk, next, [&] { return !running || wake; });
                if (wake) next = std::chrono::steady_clock::now();
            }
            wake = false;
            if (!running) break;
        }
    }

    void run() {
        SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" sampler");
        setThreadRole(ThreadRole::Sampler);
        guardThreadStack();
        for (;;) {
            try {
                loop();
                return;
            } catch (...) {
                // Nothing outside a sample is known to fail. If something does, sampling goes on.
                Sleep(kAfterFailureMs);
            }
        }
    }
};

Sampler::Sampler(const SamplerOptions& options) : impl_(std::make_unique<Impl>(options)) {}

Sampler::~Sampler() {
    stop();
}

bool Sampler::start(Callback cb) {
    stop();
    {
        std::lock_guard lk(impl_->mu);
        impl_->cb = std::move(cb);
        impl_->running = true;
        impl_->wake = false;
    }
    try {
        impl_->thread = std::thread([this] { impl_->run(); });
    } catch (const std::system_error&) {
        // Windows cannot give us a thread. The caller samples on its own thread instead (see sample()).
        std::lock_guard lk(impl_->mu);
        impl_->running = false;
        return false;
    }
    return true;
}

// The sampler's own thread never waits for a Windows service (that is what the lanes are for), so it
// is waited for however long it takes to finish the sample it is in.
void Sampler::stop() {
    {
        std::lock_guard lk(impl_->mu);
        impl_->running = false;
    }
    impl_->cv.notify_all();
    if (impl_->thread.joinable()) impl_->thread.join();
}

void Sampler::setInterval(u32 ms) {
    impl_->intervalMs.store(ms ? std::max(ms, kShortestIntervalMs) : 0);
    refreshNow();
}

u32 Sampler::interval() const {
    return impl_->intervalMs.load();
}

void Sampler::refreshNow() {
    {
        std::lock_guard lk(impl_->mu);
        impl_->wake = true;
    }
    impl_->cv.notify_all();
}

void Sampler::setDetailPid(u32 pid) {
    impl_->detailPid.store(pid);
}

void Sampler::setGpuEnabled(bool on) {
    impl_->sys.setGpuEnabled(on);
}

void Sampler::setTraceIoSource(std::function<bool(std::unordered_map<u32, TraceIo>&)> source) {
    std::lock_guard lk(impl_->mu);
    impl_->traceSource = std::move(source);
}

std::shared_ptr<const Snapshot> Sampler::sample(bool mayWait) {
    std::lock_guard lk(impl_->tickMu);
    if (auto snap = impl_->tick(mayWait)) return snap;
    auto nothing = std::make_shared<Snapshot>();
    nothing->valid = false;
    nothing->time = nowFileTime();
    nothing->monotonic = impl_->source->seconds();
    return nothing;
}

SampleTiming Sampler::lastTiming() const {
    std::lock_guard lk(impl_->tickMu);
    return impl_->timing;
}

std::shared_ptr<const Snapshot> Sampler::sampleOnce(u32 warmupMs, bool slowFigures) {
    sample();
    Sleep(warmupMs);
    // Figures that need a Windows component (GPU and clock speed, Wi-Fi, battery health) are not there
    // by themselves this soon: ask for them, and give them a bounded moment to arrive.
    if (slowFigures || impl_->sys.gpuEnabled()) impl_->sys.collectSlowOnce(kSlowFiguresWaitMs);
    return sample();
}

}   // namespace tw
