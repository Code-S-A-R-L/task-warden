#include "core/history.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <sddl.h>

#include "core/etw.h"
#include "core/fileinfo.h"
#include "core/fileinfo_files.h"
#include "core/process.h"
#include "core/resilience.h"

namespace tw {

namespace {

// How long things may take and how much may pile up. Times are in seconds.
constexpr double kNever = -1e9;   // "at" a time long ago: due at once
// a start waits this long: the image load that names the program file, and for a process that is
// gone at once its end, arrive right behind it
constexpr double kImageLoadDelay = 0.1;
// events wait this long for the first sample, which tells what the files left running
constexpr double kFirstSampleWait = 5.0;
constexpr double kWriteInterval = 2.0;   // lines are collected this long before they are written
constexpr double kRetryInterval = 5.0;   // ... and tried again this long after they could not be
constexpr double kSweepInterval = 3600.0;
constexpr double kEntriesMaxAge = 300.0;   // startup entries and tasks are read again after this long ...
constexpr double kTasksMinAge = 10.0;      // ... tasks also when none fits, but no more often than this
constexpr double kLowBudgetPause = 5.0;    // how often to see whether there are resources again to check files
constexpr double kStopPatience = 2.0;      // stop() waits this long for a thread that is in a call into Windows
constexpr double kDrainPatience = 1.5;     // ... of which this long for events that have not been recorded yet
constexpr double kFlushPatience = 20.0;
constexpr double kClearPatience = 5.0;
constexpr DWORD kPauseAfterErrorMs = 20;
constexpr size_t kMostEvents = 50'000;         // waiting to be recorded ...
constexpr size_t kMostEventText = 32u << 20;   // ... and the characters in them
// bytes of lines waiting to be written: a history that cannot be saved must not eat the memory
// instead
constexpr size_t kMostPending = 8u << 20;
constexpr size_t kMostJobs = 100'000;      // records waiting to be described or checked
constexpr size_t kMostRemembered = 4096;   // facts about files, names of accounts
constexpr size_t kTrimSlack = 512;         // records are dropped this many at a time
// while kernel events come in, a process that this many samples lack has ended without one
constexpr u32 kSamplesMissed = 3;
constexpr size_t kImportBatch = 256;            // events of a trace taken in before others get the lock again
constexpr u64 kLargestChecked = 512ull << 20;   // bytes: a larger program file is not checked

using Clock = std::chrono::duration<double>;
using HostedServices = std::shared_ptr<const std::vector<std::wstring>>;

std::wstring accountName(const std::wstring& sidText) {
    PSID sid = nullptr;
    if (sidText.empty() || !haveDll(L"advapi32.dll") || !ConvertStringSidToSidW(sidText.c_str(), &sid)) return sidText;
    std::wstring name, domain;
    const bool known = lookupSid(sid, name, domain);
    LocalFree(sid);
    if (!known || name.empty()) return sidText;
    return domain.empty() ? name : domain + L"\\" + name;
}

bool askProcess(u32 pid, ProcessHistory::Alive& out) {
    const Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!h || !GetProcessTimes(h.get(), &created, &exited, &kernel, &user)) return false;
    out.created = fileTimeToU64(created);
    out.path = processImagePath(h.get());
    out.integrity = processIntegrity(h.get());
    return true;
}

ProcessHistory::ProgramFile lookAtFile(const std::wstring& path) {
    ProcessHistory::ProgramFile f;
    BY_HANDLE_FILE_INFORMATION info{};
    const Handle file(CreateFileW(longPath(path).c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file || !GetFileInformationByHandle(file.get(), &info)) return f;
    const u64 written = fileTimeToU64(info.ftLastWriteTime);
    f.there = true;
    f.size = static_cast<u64>(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
    f.changed = std::max(written, fileTimeToU64(info.ftCreationTime));
    f.state = format(L"%08x|%08x%08x|%llu|%llu", info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                     f.size, written);
    return f;
}

ProcessHistory::CheckedFile checkContent(const std::wstring& path, const std::function<bool()>& giveUp) {
    ProcessHistory::CheckedFile c;
    VerifyOptions options;
    options.cancelled = giveUp;
    SignatureInfo signature = verifySignature(path, options);
    c.sign = signature.state;
    c.signer = std::move(signature.signer);
    if (!sha256File(path, c.sha256, [&giveUp](u64, u64) { return !giveUp(); })) c.sha256.clear();
    return c;
}

ProcessHistory::Sources complete(ProcessHistory::Sources s) {
    if (!s.now) s.now = nowFileTime;
    if (!s.seconds) s.seconds = monotonicSeconds;
    if (!s.process) s.process = askProcess;
    if (!s.account) s.account = accountName;
    if (!s.startupEntries) s.startupEntries = enumStartupItems;
    if (!s.scheduledTasks) s.scheduledTasks = enumAllScheduledTasks;
    if (!s.programFile) s.programFile = lookAtFile;
    if (!s.check) s.check = checkContent;
    return s;
}

// The program's own trace. (It has to exist until stop() has returned: nobody asks it after that.)
class LiveTrace final : public ProcessHistory::Trace {
public:
    explicit LiveTrace(const EventTracer& tracer) : tracer_(tracer) {}
    bool running() const override { return tracer_.running(); }
    u64 eventsLost() const override { return tracer_.eventsLost(); }
    std::wstring processImagePath(u32 pid, u64 time) const override { return tracer_.processImagePath(pid, time); }
    std::wstring processName(u32 pid, u64 time) const override { return tracer_.processName(pid, time); }

private:
    const EventTracer& tracer_;
};

// Can a process whose program file is at `path` be the one the kernel reported under this name? The
// kernel's name ends after 14 or 15 characters.
bool nameFits(const std::wstring& kernelName, const std::wstring& path) {
    constexpr size_t kCut = 14;
    const bool plain = std::all_of(kernelName.begin(), kernelName.end(),
                                   [](wchar_t ch) { return ch >= 0x20 && ch < 0x7F && ch != L'?'; });
    if (kernelName.empty() || path.empty() || !plain) return true;   // nothing to compare
    const std::wstring name = baseName(path);
    return kernelName.size() >= kCut ? startsWithI(name, kernelName) : equalsI(name, kernelName);
}

// What a kernel event says about a process that started, or was running when the trace began.
ProcRecord recordOf(const ProcLife& life) {
    ProcRecord r;
    r.pid = life.pid;
    r.ppid = life.ppid;
    r.start = life.time;
    r.startFromEvent = true;
    r.session = life.session;
    r.commandLine = life.commandLine;
    if (life.creatorPid && life.creatorPid != life.ppid && life.creatorPid != life.pid) r.creatorPid = life.creatorPid;
    return r;
}

// Settles the program of a record: the path somebody observed, else what the command line suggests.
void setProgram(ProcRecord& r, std::wstring observed, const std::wstring& kernelName) {
    r.path = std::move(observed);
    r.pathGuessed = false;
    if (r.path.empty()) {
        r.path = hist::programFromCommandLine(r.commandLine);
        if (!nameFits(kernelName, r.path)) r.path.clear();
        r.pathGuessed = !r.path.empty();
    }
    r.name = r.path.empty() ? kernelName : baseName(r.path);
    hist::cutTexts(r);
}

ProcRecord recordOf(const ProcIdentity& p) {
    ProcRecord r;
    r.pid = p.pid;
    r.ppid = p.ppid;
    r.start = p.createTime;
    r.id = recordId(r.start, r.pid);
    r.session = p.session;
    r.name = p.name;
    r.path = p.path;
    r.commandLine = p.commandLine;
    // (what is written down for later is not assumed)
    if (!p.user.empty() && !p.userInferred) r.user = p.domain.empty() ? p.user : p.domain + L"\\" + p.user;
    r.integrity = p.integrity;
    hist::cutTexts(r);
    return r;
}

u64 apart(u64 a, u64 b) {
    return a > b ? a - b : b - a;
}

}   // namespace

// Three kinds of thread meet here. Those of the caller bring samples, events and questions, and
// must not be held up. The recorder's thread turns events into records and writes the files. The
// helper's thread does whatever can take long because another part of Windows answers: naming the
// origin of a process (registry, Task Scheduler, account names) and checking its program file.
struct ProcessHistory::Impl {
    mutable std::mutex mu;   // everything below, unless it says otherwise
    std::condition_variable wakeRecorder, wakeHelper;
    std::condition_variable changed;   // something that somebody may wait for has happened

    Config cfg;                            // (its sources are complete)
    std::function<double()> clock;         // the one of the sources, from the moment start() begins
    std::shared_ptr<const Trace> trace;    // null: there is none
    const EventTracer* tracer = nullptr;   // the one start() was given
    EventTracer* connected = nullptr;      // the same, when its process listener is ours to take away again
    u32 traceInUse = 0;                    // threads that are asking it something right now
    double seconds() const { return clock ? clock() : monotonicSeconds(); }

    // ---- the records. An index and a list by process id go with them; insert(), commit() and trim()
    // keep the three in step also when memory runs out half-way.
    struct Slot {
        Shared rec;
        u64 piece = 0;             // a history file its first line is in, or in a later one; 0: in none
        bool askedAgain = false;   // its services became known after it had been described
    };
    std::vector<Slot> recs;                            // in the order they were learned of
    std::unordered_map<u64, size_t> index;             // id -> position in recs
    std::unordered_map<u32, std::vector<u64>> byPid;   // process id -> records, by start
    std::atomic<u64> rev{1};

    // ---- who has which process id
    std::unordered_map<u32, u64> live;   // process id -> the record of the process that has it now
    struct Carried {
        u64 id = 0;
        double since = 0;   // (seconds())
    };
    // records of processes that may or may not still run, from the files or a trace: the first
    // sample taken after `since` tells
    std::unordered_multimap<u32, Carried> carried;
    struct Missing {
        u32 samples = 0;   // how many have been without it
        u64 noticed = 0;   // when the first of them was taken
        bool hasExitCode = false;
        u32 exitCode = 0;
    };
    std::unordered_map<u32, Missing> missing;           // processes in `live` that the latest sample did not have
    std::unordered_map<u64, HostedServices> services;   // record -> the services running in it, from the latest sample
    std::unordered_map<std::wstring, std::wstring> accounts;   // SID -> name, as far as looked up
    // records made from a sample that still need their parent, their lines and a description.
    // (Empty between samples, unless one was cut short by lack of memory.)
    std::vector<u64> newborn;
    bool sampled = false;   // there has been a sample
    bool afresh = false;    // everything was forgotten: the next sample starts over
    u64 latestSample = 0;   // when the latest was taken (FILETIME)

    // ---- work waiting
    struct Pending {
        ProcLife life;
        double at = 0;
    };
    std::deque<Pending> events;                   // from the kernel
    size_t eventText = 0;                         // characters in them
    std::unordered_map<u32, u32> startsWaiting;   // process id -> how many starts of it are among them
    struct Job {
        u64 id = 0;
        std::wstring sid;   // the account to name, when the record does not know it yet
    };
    std::deque<Job> toDescribe;
    std::deque<u64> toCheck;
    std::string pending;   // lines waiting to be written
    bool gap = false;      // some were dropped: what still runs has to be written down again

    // ---- the state of things
    std::thread recorder, helper;
    u64 run = 0;     // counts start(): a thread left behind by an earlier one sees that it is
    u64 epoch = 0;   // counts clear(): what was begun before one is not recorded after it
    bool started = false, stopping = false;
    bool starting = false;   // start() is reading the files, outside the lock
    // stop() arrived meanwhile: start() abandons what it read and does not start
    std::atomic<bool> giveUpLoading{false};
    bool recording = false, helping = false;   // the threads exist
    bool recorderBusy = false, describing = false;
    bool recorderDone = true, helperDone = true;
    u32 flushing = 0;   // threads waiting in flush(): nothing is put off for later
    double startedAt = 0, stopBy = 0;
    double nextSave = kNever, nextSweep = kNever;
    bool sweepDue = false;   // the settings changed, or it is time: look at the files again
    bool unsaved = false;    // `batch` is not empty
    u64 writingTo = 0;       // the history file being written, or the day's first
    // history files up to this one are deleted, and what still runs was written down again
    u64 carriedOver = 0;
    Status state;            // (its `problem` is the one with writing the files)
    std::wstring standing;   // a problem that start() met and that does not go away

    // ---- the files. Whoever touches these holds fileMu, and takes it before mu.
    std::timed_mutex fileMu;
    // (the pointer itself is changed under mu.) Null: nothing is ever written or deleted
    std::shared_ptr<hist::Writer> writer;
    std::string batch;   // lines on their way to the file

    // A thread's idea of when it is: work that was begun in an earlier one is not finished.
    struct Stamp {
        u64 run = 0, epoch = 0;
    };
    Stamp stamp() const { return {run, epoch}; }
    bool current(const Stamp& s) const { return s.run == run && s.epoch == epoch; }

    // ================================================================ records (mu held)
    Shared get(u64 id) const {
        auto it = index.find(id);
        return it == index.end() ? nullptr : recs[it->second].rec;
    }

    // Adds a record that is not there yet. When this throws, nothing has changed.
    void insert(Shared rec) {
        const u64 id = rec->id;
        std::vector<u64>& ids = byPid[rec->pid];   // (an empty list that stays behind does no harm)
        const auto place = std::upper_bound(ids.begin(), ids.end(), rec->start, [&](u64 start, u64 other) {
            const Shared o = get(other);
            return o && start < o->start;
        });
        const ptrdiff_t position = place - ids.begin();
        ids.reserve(ids.size() + 1);
        recs.push_back(Slot{std::move(rec)});
        try {
            index.emplace(id, recs.size() - 1);
        } catch (...) {
            recs.pop_back();
            throw;
        }
        ids.insert(ids.begin() + position, id);   // (there is room: cannot fail)
    }

    // Puts a new or changed record in its place, with the lines that say so in the files. `whole`:
    // the lines are all there is to say about it.
    void commit(ProcRecord&& r, const std::string& lines, bool whole) {
        const u64 id = r.id;
        Shared made = std::make_shared<const ProcRecord>(std::move(r));
        if (auto it = index.find(id); it != index.end())
            recs[it->second].rec = std::move(made);
        else
            insert(std::move(made));
        rev.fetch_add(1);
        queueLines(recs[index.find(id)->second], lines, whole);
    }

    bool wantsDisk() const { return writer && cfg.keepOnDisk && recording; }

    // Never fails: a line there is no room for is counted as lost.
    void queueLines(Slot& slot, const std::string& lines, bool whole) noexcept {
        if (!wantsDisk() || lines.empty() || !slot.rec->start) return;
        // the files know nothing of this process: a line about it would mean nothing
        if (!whole && !slot.piece) return;
        const bool first = pending.empty();
        bool kept = pending.size() + lines.size() <= kMostPending;
        if (kept) {
            try {
                pending += lines;
            } catch (const std::bad_alloc&) {
                kept = false;
            }
        }
        if (!kept) {
            state.linesLost += (u64)std::count(lines.begin(), lines.end(), '\n');
            gap = gap || whole;
            return;
        }
        if (whole) slot.piece = std::max<u64>(writingTo, 1);
        if (first) wakeRecorder.notify_one();
    }

    // Adds to a record what `more` knows beyond it.
    void learn(u64 id, const ProcRecord& more) {
        const Shared cur = get(id);
        if (!cur) return;
        ProcRecord r = *cur, news;
        hist::mergeFacts(r, more);
        if (!hist::newFacts(*cur, r, news)) return;
        commit(std::move(r), hist::laterLine(news), false);
    }

    // `when` is the moment it ended (Exact), or one by which it had (Approximate).
    void endRecord(u64 id, EndKind kind, u64 when, bool hasCode = false, u32 code = 0) {
        const Shared cur = get(id);
        // only what is exact improves on an end
        if (!cur || cur->endKind == EndKind::Exact || (cur->isEnded() && kind != EndKind::Exact)) return;
        ProcRecord r = *cur;
        r.endKind = kind;
        r.end = kind == EndKind::NotSeen ? 0 : std::max(when, r.start);
        r.hasExitCode = hasCode;
        r.exitCode = hasCode ? code : 0;
        const std::string line = hist::endLine(r);
        commit(std::move(r), line, false);
    }

    // It runs after all: a sample has it that was taken after it had been given up.
    void reopen(u64 id) {
        const Shared cur = get(id);
        if (!cur || !cur->isEnded()) return;
        ProcRecord r = *cur;
        r.endKind = EndKind::Running;
        r.end = 0;
        r.hasExitCode = false;
        r.exitCode = 0;
        const std::string line = hist::endLine(r);
        commit(std::move(r), line, false);
    }

    // Lets the oldest records go that have ended; what still runs stays. When this throws, nothing
    // has changed.
    void trim() {
        if (!cfg.maxRecords || recs.size() <= (size_t)cfg.maxRecords + kTrimSlack) return;
        std::vector<u64> starts;
        for (const Slot& s : recs)
            if (s.rec->isEnded()) starts.push_back(s.rec->start);
        size_t drop = std::min(recs.size() - cfg.maxRecords, starts.size());
        if (!drop) return;
        std::nth_element(starts.begin(), starts.begin() + (ptrdiff_t)(drop - 1), starts.end());
        const u64 last = starts[drop - 1];
        std::vector<Slot> kept;
        std::unordered_map<u64, size_t> keptIndex;
        std::unordered_map<u32, std::vector<u64>> keptByPid;
        kept.reserve(recs.size() - drop);
        for (const Slot& s : recs) {
            if (drop && s.rec->isEnded() && s.rec->start <= last) {
                --drop;
                continue;
            }
            keptIndex.emplace(s.rec->id, kept.size());
            kept.push_back(s);
        }
        for (const auto& [pid, ids] : byPid)
            for (const u64 id : ids)
                if (keptIndex.count(id)) keptByPid[pid].push_back(id);
        recs.swap(kept);
        index.swap(keptIndex);
        byPid.swap(keptByPid);
        rev.fetch_add(1);
    }

    // ================================================================ whose process id is it (mu held)
    bool isCarried(u32 pid, u64 id) const {
        const auto [from, to] = carried.equal_range(pid);
        return std::any_of(from, to, [&](const auto& c) { return c.second.id == id; });
    }

    // `id` is the process that has this process id now, since `when`. Whoever had it before has ended.
    void setLive(u32 pid, u64 id, u64 when) {
        if (auto it = live.find(pid); it != live.end() && it->second != id)
            endRecord(it->second, EndKind::Approximate, when);
        live[pid] = id;
        missing.erase(pid);
        const auto [from, to] = carried.equal_range(pid);
        for (auto it = from; it != to; ++it) {
            if (it->second.id != id) continue;
            carried.erase(it);
            break;
        }
    }

    // The process that had this id at that moment: the parent of one that started then. Not a
    // carried record: nobody knows yet whether that process still has the id.
    Shared holderAt(u32 pid, u64 when) const {
        const auto list = byPid.find(pid);
        if (!pid || list == byPid.end()) return nullptr;
        // when nobody had it exactly then: times of events and of processes come from different
        // clocks
        Shared closest;
        u64 closestBy = kSameStart;
        for (auto id = list->second.rbegin(); id != list->second.rend(); ++id) {
            const Shared r = get(*id);
            if (!r || isCarried(pid, *id)) continue;
            u64 offBy = 0;
            if (r->start > when)
                offBy = r->start - when;
            else if (r->endNotSeen())
                offBy = when - r->start;   // (known to have run only when it started)
            else if (r->isEnded() && r->end < when)
                offBy = when - r->end;
            if (!offBy) return r;
            if (offBy >= closestBy) continue;
            closest = r;
            closestBy = offBy;
        }
        return closest;
    }

    // The record of the process with this id that Windows says was created at that time.
    Shared match(u32 pid, u64 created) const {
        const auto list = byPid.find(pid);
        if (list == byPid.end()) return nullptr;
        Shared close;
        for (const u64 id : list->second) {
            const Shared r = get(id);
            if (!r) continue;
            if (r->start == created) return r;
            if (r->startedAt(created) && !(r->endKind == EndKind::Exact && r->end <= created)) close = r;
        }
        return close;
    }

    // The record of the process whose start the kernel reported at `at`. When the id has been given
    // away again, `next` is when (0: it has not): a record nearer to that is the next process's.
    // `timed`: the process's creation time is known as well, and match() has found nobody with it.
    Shared matchEvent(u32 pid, u64 at, u64 next, bool timed) const {
        const auto list = byPid.find(pid);
        if (list == byPid.end()) return nullptr;
        Shared closest;
        for (const u64 id : list->second) {
            const Shared r = get(id);
            if (!r || !sameStart(r->start, at) || (next && apart(r->start, next) < apart(r->start, at))) continue;
            if (timed && !r->startFromEvent) continue;   // its creation time is another one
            if (r->endKind == EndKind::Exact && r->end <= at && r->start != at) continue;
            if (!closest || apart(r->start, at) < apart(closest->start, at)) closest = r;
        }
        return closest;
    }

    // When the next start of this process id was, among the events that wait. 0: there is none.
    u64 nextStart(u32 pid) const {
        if (!startsWaiting.count(pid)) return 0;
        for (const Pending& p : events)
            if (p.life.pid == pid && p.life.what == ProcLife::What::Start) return p.life.time;
        return 0;
    }

    void linkParent(ProcRecord& r) const {
        const Shared parent = holderAt(r.ppid, r.start);
        if (!parent || parent->id == r.id) return;
        r.parentId = parent->id;
        r.parentStart = parent->start;
    }

    // ================================================================ work for the helper (mu held)
    void describeLater(u64 id, std::wstring sid = {}) {
        if (!helping) return;
        if (toDescribe.size() >= kMostJobs) {
            ++state.itemsFailed;
            return;
        }
        toDescribe.push_back(Job{id, std::move(sid)});
        wakeHelper.notify_one();
    }
    void checkLater(u64 id) noexcept {
        // (the record then says "not checked")
        if (!helping || !cfg.checkFiles || toCheck.size() >= kMostJobs) return;
        try {
            toCheck.push_back(id);
            wakeHelper.notify_one();
        } catch (const std::bad_alloc&) {
            ++state.itemsFailed;
        }
    }

    // ================================================================ samples (mu held)
    void takeSample(const Snapshot& snap, bool eventsRunning) {
        const double taken = snap.monotonic > 0 ? snap.monotonic : seconds();
        const bool newcomers = sampled && !afresh;   // what is new in it has only just started (and is worth checking)
        services.clear();
        std::unordered_set<u32> present;
        present.reserve(snap.procs.size() * 2);
        // (here, where it can still fail without leaving anything half done)
        newborn.reserve(newborn.size() + snap.procs.size());
        for (const ProcRow& row : snap.procs) {
            if ((row.flags & PF_Pseudo) || row.id->pid == 0) continue;
            present.insert(row.id->pid);
            const u64 id = takeProcess(*row.id, snap.time);
            if (id && row.services && !row.services->empty()) takeServices(id, row.services);
        }
        // Parents are looked up once every process of this sample has its record: a parent and its
        // child found in the same sample must find each other whichever comes first in the list.
        for (const u64 id : newborn) {
            const Shared cur = get(id);
            if (!cur) continue;
            ProcRecord r = *cur;
            linkParent(r);
            const std::string lines = hist::allLines(r);
            commit(std::move(r), lines, true);
            describeLater(id);
            if (newcomers) checkLater(id);
        }
        newborn.clear();
        closeCarried(taken);
        closeGone(snap, present, eventsRunning);
        sampled = true;
        afresh = false;
        latestSample = snap.time;
        trim();
    }

    // One process of a sample. Returns its record, or 0 when the sample is too old to say anything
    // about it. A record made here goes to `newborn`; its lines are not written yet.
    u64 takeProcess(const ProcIdentity& p, u64 sampleTime) {
        Shared cur;
        if (auto it = live.find(p.pid); it != live.end()) cur = get(it->second);
        // (normally the process that had the id a sample ago still has it)
        if (!cur || !cur->startedAt(p.createTime)) {
            const Shared holder = cur;
            cur = match(p.pid, p.createTime);
            if (!cur) {
                ProcRecord r = recordOf(p);
                const u64 id = r.id;
                // the id has been given away since the sample was taken
                const bool past = holder && holder->start > sampleTime;
                if (past) {
                    r.endKind = EndKind::Approximate;
                    r.end = holder->start;
                }
                commit(std::move(r), {}, false);
                newborn.push_back(id);   // (there is room: cannot fail)
                if (past) return 0;
                setLive(p.pid, id, p.createTime);
                return id;
            }
            // it has ended since the sample was taken
            if (cur->endKind == EndKind::Exact || (cur->endKind == EndKind::Approximate && cur->end >= sampleTime))
                return 0;
            if (cur->isEnded()) reopen(cur->id);
            setLive(p.pid, cur->id, p.createTime);
        }
        missing.erase(p.pid);
        // A sample knows things the kernel event did not say.
        const bool newPath = (cur->path.empty() || cur->pathGuessed) && !p.path.empty();
        if (newPath || (cur->user.empty() && !p.user.empty() && !p.userInferred) ||
            (cur->integrity == Integrity::Unknown && p.integrity != Integrity::Unknown) ||
            (cur->commandLine.empty() && !p.commandLine.empty())) {
            learn(cur->id, recordOf(p));
            if (newPath) checkLater(cur->id);
        }
        return cur->id;
    }

    void takeServices(u64 id, const HostedServices& list) {
        services[id] = list;
        Slot& slot = recs[index.find(id)->second];
        const ProcOrigin& o = slot.rec->origin;
        if (slot.askedAgain || !o.described || o.kind != OriginKind::Service || !o.target.empty()) return;
        describeLater(id);   // described before the service manager had been heard: it can be named now
        slot.askedAgain = true;
    }

    // What was left open and this sample did not find has ended, at a time nobody saw.
    void closeCarried(double taken) {
        for (auto it = carried.begin(); it != carried.end();) {
            if (it->second.since >= taken) {   // the sample is older than the question
                ++it;
                continue;
            }
            endRecord(it->second.id, EndKind::NotSeen, 0);
            it = carried.erase(it);
        }
    }

    // Processes that are gone since the last sample. While kernel events come in, the end is reported
    // there, and only one that never is gets closed here, kSamplesMissed samples later.
    void closeGone(const Snapshot& snap, const std::unordered_set<u32>& present, bool eventsRunning) {
        std::unordered_map<u32, const ProcRow*> exited;
        for (const ProcRow& row : snap.exited)
            exited[row.id->pid] = &row;
        for (auto it = live.begin(); it != live.end();) {
            const auto [pid, id] = *it;
            const Shared cur = get(id);
            if (cur && (present.count(pid) || cur->start > snap.time)) {   // (or it started after the sample was taken)
                ++it;
                continue;
            }
            Missing& m = missing[pid];
            if (!m.samples++) {
                // Only the first sample without a process has its last row, with the exit code.
                m.noticed = snap.time;
                if (auto row = exited.find(pid);
                    cur && row != exited.end() && cur->startedAt(row->second->id->createTime)) {
                    m.hasExitCode = row->second->hasExitCode;
                    m.exitCode = row->second->exitCode;
                }
            }
            if (eventsRunning && m.samples < kSamplesMissed) {
                ++it;
                continue;
            }
            endRecord(id, EndKind::Approximate, m.noticed, m.hasExitCode, m.exitCode);
            missing.erase(pid);
            it = live.erase(it);
        }
    }

    // ================================================================ kernel events
    // On the trace thread: only puts the event in the queue.
    void arrived(const ProcLife& life) {
        try {
            Pending p{life};
            p.life.commandLine = hist::cutText(std::move(p.life.commandLine), hist::kCommandLineChars);
            const size_t text = p.life.commandLine.size();
            std::lock_guard lk(mu);
            p.at = seconds();
            // (While start() reads the files, events wait: reading can take seconds, and what starts and
            // ends in that time would otherwise be missed.)
            if (!starting && (!started || !recording)) return;
            if (events.size() >= kMostEvents || eventText + text > kMostEventText) {
                ++state.eventsLost;
                return;
            }
            events.push_back(std::move(p));
            if (life.what == ProcLife::What::Start) {
                try {
                    ++startsWaiting[life.pid];
                } catch (...) {
                    events.pop_back();
                    throw;
                }
            }
            eventText += text;
            wakeRecorder.notify_one();
        } catch (const std::bad_alloc&) {
            std::lock_guard lk(mu);
            ++state.eventsLost;
        }
    }

    // Asks the trace about a process that may have gone. (Not under mu, and stop() waits for it.)
    void askTrace(const ProcLife& life, std::wstring& path, std::wstring& creator) {
        std::shared_ptr<const Trace> t;
        {
            std::lock_guard lk(mu);
            t = trace;
            if (!t) return;
            ++traceInUse;
        }
        const ScopeExit done{[&] {
            std::lock_guard lk(mu);
            --traceInUse;
            changed.notify_all();
        }};
        path = t->processImagePath(life.pid, life.time);
        if (life.creatorPid) creator = t->processName(life.creatorPid, life.time);
    }

    // `hurry`: the program is ending, nothing is looked up that could take long.
    void handle(const ProcLife& life, const Stamp& since, bool hurry) {
        switch (life.what) {
            case ProcLife::What::Start: processStarted(life, since, hurry); break;
            case ProcLife::What::End: processEnded(life, since); break;
            case ProcLife::What::Running: processWasRunning(life, since); break;
        }
    }

    void processStarted(const ProcLife& life, const Stamp& since, bool hurry) {
        ProcRecord r = recordOf(life);
        r.exact = true;
        // Ask the process itself, if it is still there (and is the one the event was about).
        Alive alive;
        const bool asked =
            cfgProcess(life.pid, alive) && sameStart(alive.created, life.time) && nameFits(life.imageName, alive.path);
        std::wstring traced, creatorName;
        askTrace(life, traced, creatorName);
        if (!nameFits(life.imageName, traced)) traced.clear();

        std::lock_guard lk(mu);
        if (!current(since)) return;
        const u64 next = nextStart(life.pid);
        const bool itself = asked && !(next && apart(alive.created, next) < apart(alive.created, life.time));
        if (itself) {
            r.start = alive.created;
            r.startFromEvent = false;
            r.integrity = alive.integrity;
        }
        setProgram(r, itself && !alive.path.empty() ? alive.path : traced, life.imageName);
        std::wstring sid = life.userSid;
        if (auto known = accounts.find(sid); known != accounts.end() || hurry) {
            r.user = known != accounts.end() ? known->second : sid;
            sid.clear();
        }
        linkParent(r);
        if (r.creatorPid) {
            const Shared creator = holderAt(r.creatorPid, r.start);
            r.creatorName = creator ? creator->name : creatorName;
        }

        Shared known = itself ? match(r.pid, r.start) : nullptr;
        if (!known) known = matchEvent(r.pid, life.time, next, itself);
        if (known) {
            r.id = known->id;
            learn(r.id, r);   // a sample had found it already: add what only the event knows
        } else {
            r.id = recordId(r.start, r.pid);
            const std::string lines = hist::allLines(r);
            commit(ProcRecord(r), lines, true);
        }
        if (!known || !known->isEnded()) takeId(r.pid, r.id, known ? known->start : r.start);
        describeLater(r.id, std::move(sid));
        checkLater(r.id);
        trim();
    }

    // A process that has started takes its id - unless this is old news, and a later process has it.
    void takeId(u32 pid, u64 id, u64 start) {
        if (auto it = live.find(pid); it != live.end() && it->second != id)
            if (const Shared holder = get(it->second); holder && holder->start > start) {
                endRecord(id, EndKind::Approximate, holder->start);
                return;
            }
        setLive(pid, id, start);
    }

    // Did a sample still have this process some time after `when`? Then that was not the moment it
    // ended, but some other process with its id did. (mu held)
    bool seenAfter(const ProcRecord& r, u64 when) const {
        const auto it = live.find(r.pid);
        return it != live.end() && it->second == r.id && !missing.count(r.pid) && r.start <= latestSample &&
               latestSample > when + kSameStart;
    }

    // Events come in the order things happened, so an end belongs to the first process with that id
    // whose end has not been reported. It can have been noticed at a sample in the meantime, and the
    // id can belong to another process by now.
    void processEnded(const ProcLife& life, const Stamp& since) {
        std::lock_guard lk(mu);
        const auto list = byPid.find(life.pid);
        if (!current(since) || list == byPid.end()) return;
        for (const u64 id : list->second) {
            const Shared r = get(id);
            if (!r || isCarried(life.pid, id)) continue;
            // this one and those after it started later
            if (r->start > life.time && !sameStart(r->start, life.time)) return;
            const bool waiting = !r->isEnded() ? !seenAfter(*r, life.time)
                                               : r->endKind == EndKind::Approximate && r->end + kSameStart >= life.time;
            if (!waiting) continue;
            endRecord(id, EndKind::Exact, life.time, true, life.exitCode);
            if (auto it = live.find(life.pid); it != live.end() && it->second == id) live.erase(it);
            missing.erase(life.pid);
            return;
        }
    }

    // It was running when the trace began: the event still carries its command line.
    void processWasRunning(const ProcLife& life, const Stamp& since) {
        std::lock_guard lk(mu);
        const auto it = live.find(life.pid);
        if (!current(since) || it == live.end()) return;
        const Shared cur = get(it->second);
        if (!cur || !cur->commandLine.empty() || cur->start > life.time) return;
        ProcRecord more;
        more.commandLine = hist::cutText(life.commandLine, hist::kCommandLineChars);
        learn(cur->id, more);
    }

    bool cfgProcess(u32 pid, Alive& out) {
        std::function<bool(u32, Alive&)> ask;
        {
            std::lock_guard lk(mu);
            ask = cfg.sources.process;
        }
        return ask && ask(pid, out);
    }

    // ================================================================ the recorder's thread
    void record(u64 mine) {
        setThreadRole(ThreadRole::Background);
        SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" process history");
        for (bool more = true; more;) {
            try {
                more = recordNext(mine);
            } catch (const std::exception&) {
                // Out of memory, or something nobody foresaw: this one item is lost, the recorder
                // carries on - after a moment, in case it is not the item that is to blame.
                noteFailure(mine);
            }
            heartbeat();   // (an item is done: see steppedBack in core/resilience_resources.h)
        }
        std::lock_guard lk(mu);
        if (run == mine) recorderDone = true;
        changed.notify_all();
    }

    void noteFailure(u64 mine) {
        {
            std::lock_guard lk(mu);
            if (run == mine) ++state.itemsFailed;
        }
        Sleep(kPauseAfterErrorMs);
    }

    // When the event at the front is to be dealt with (mu held).
    double eventDue() const {
        if (stopping) return kNever;
        if (!sampled && !carried.empty() && !flushing) return startedAt + kFirstSampleWait;
        return events.front().life.what == ProcLife::What::Start ? events.front().at + kImageLoadDelay : kNever;
    }
    bool filesWaiting() const { return writer && (unsaved || !pending.empty() || sweepDue); }

    // What the recorder does in one go: one event, and the files when it is time for them.
    struct Round {
        ProcLife life;
        Stamp now;
        bool have = false;    // there is an event, `life`
        bool save = false;    // write the files
        bool hurry = false;   // (the history is stopping)
        bool last = false;    // nothing comes after this
    };
    // The next one. Nothing: there is nothing to do before `due`. (mu held)
    std::optional<Round> nextRound(double& due) {
        const double t = seconds();
        if (t >= nextSweep) {
            sweepDue = true;
            nextSweep = t + kSweepInterval;
        }
        due = nextSweep;
        if (!events.empty()) due = std::min(due, eventDue());
        if (filesWaiting()) due = std::min(due, nextSave);
        if (!stopping && due > t) return std::nullopt;
        if (stopping && t > stopBy) {
            state.eventsLost += events.size();
            dropEvents();
        }
        Round r;
        if (!events.empty() && eventDue() <= t) {
            r.life = takeEvent();
            r.have = true;
        }
        r.last = stopping && events.empty();
        r.save = r.last || (filesWaiting() && nextSave <= t);
        r.hurry = stopping;
        r.now = stamp();
        recorderBusy = r.have;
        return r;
    }
    void perform(const Round& r) {
        if (r.have) handle(r.life, r.now, r.hurry);
        if (r.save) saveLines(false, kStopPatience);
    }

    // Waits for the next one. False: that was the last.
    bool recordNext(u64 mine) {
        std::optional<Round> round;
        {
            std::unique_lock lk(mu);
            if (run != mine) return false;
            recorderBusy = false;
            changed.notify_all();
            for (double due = 0; !(round = nextRound(due));) {
                wakeRecorder.wait_for(lk, Clock(due - seconds()));
                if (run != mine) return false;
            }
        }
        perform(*round);
        return !round->last;
    }

    ProcLife takeEvent() {   // (mu held)
        ProcLife life = std::move(events.front().life);
        events.pop_front();
        eventText -= std::min(eventText, life.commandLine.size());
        if (life.what == ProcLife::What::Start)
            if (auto n = startsWaiting.find(life.pid); n != startsWaiting.end() && --n->second == 0)
                startsWaiting.erase(n);
        return life;
    }
    void dropEvents() noexcept {   // (mu held)
        events.clear();
        startsWaiting.clear();
        eventText = 0;
    }

    // ================================================================ the files
    // Writes what is waiting and sweeps if that is due. Any thread may call this; one at a time
    // gets to, and the lines keep their order. False: something that should be in the files is not.
    bool saveLines(bool durable, double patience) {
        std::unique_lock files(fileMu, Clock(patience));
        if (!files) return false;
        constexpr int kMostRounds = 4;   // (making room can mean that something has to be written again)
        for (int round = 0; round < kMostRounds; ++round) {
            std::shared_ptr<hist::Writer> w;
            hist::Limits limits;
            std::wstring dir;
            u64 now = 0;
            bool sweep = false;
            {
                std::lock_guard lk(mu);
                w = writer;
                if (!w) return cfg.dir.empty() || cfg.readOnly || !cfg.keepOnDisk;
                if (batch.empty()) batch.swap(pending);
                unsaved = !batch.empty();
                sweep = std::exchange(sweepDue, false);
                dir = cfg.dir;
                now = cfg.sources.now();
                limits.sweep = cfg.sweep;
                limits.keepDays = cfg.keepDays;
                limits.maxBytes = (u64)cfg.maxDiskMb << 20;
            }
            if (batch.empty() && !sweep) return true;
            std::wstring problem;
            if (!w->isOpen() && (!batch.empty() || hist::folderExists(dir))) problem = w->open(dir);
            if (w->isOpen()) {
                if (sweep) w->sweep(limits, now);
                if (!batch.empty()) problem = w->append(batch, limits, now, durable);
            }
            std::lock_guard lk(mu);
            if (w != writer) return problem.empty();   // (stopped meanwhile)
            unsaved = !batch.empty();
            nextSave = seconds() + (problem.empty() ? kWriteInterval : kRetryInterval);
            state.saving = wantsDisk() && problem.empty() && w->isOpen();
            state.otherWriter = w->busy();
            state.problem = problem;
            writingTo = w->current() ? w->current() : hist::pieceKey(hist::dayOf(now), 0);
            if (!problem.empty()) {
                sweepDue = sweepDue || sweep;
                return false;
            }
            if (w->deletedUpTo() > carriedOver) {
                carriedOver = w->deletedUpTo();
                writeAgain(carriedOver);
            }
            if (std::exchange(gap, false)) writeAgain(0);
            if (pending.empty()) return true;
        }
        return true;
    }

    // Writes down everything about the processes that still run and whose first line is in no file
    // later than `deleted`: that file is gone, or the line never got into one. (mu held)
    void writeAgain(u64 deleted) {
        for (Slot& slot : recs)
            if (!slot.rec->isEnded() && slot.piece <= deleted) queueLines(slot, hist::allLines(*slot.rec), true);
    }

    // ================================================================ the helper's thread
    // What the helper has read already. (Only its own thread uses this.)
    struct LookUps {
        std::vector<StartupItem> startup, tasks;
        double startupAt = kNever, tasksAt = kNever;
        std::unordered_map<std::wstring, CheckedFile> files;   // by ProgramFile::state
    };
    LookUps stepping;   // without threads: of whoever calls step()

    void help(u64 mine) {
        setThreadRole(ThreadRole::Background);
        SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" process history: look-ups");
        LookUps known;
        for (bool more = true; more;) {
            try {
                more = helpNext(mine, known);
            } catch (const std::exception&) {
                noteFailure(mine);
            }
            heartbeat();
        }
        std::lock_guard lk(mu);
        if (run == mine) helperDone = true;
        changed.notify_all();
    }

    // What the helper does in one go: one process to describe, or one program file to check.
    struct Task {
        Job job;         // (its id is 0: a file)
        u64 check = 0;   // the record of a process with that file
        Stamp now;
    };
    std::optional<Task> nextTask() {   // (mu held)
        Task t;
        if (!toDescribe.empty()) {
            t.job = std::move(toDescribe.front());
            toDescribe.pop_front();
            describing = true;
        } else if (!toCheck.empty() && budget() > Budget::Lean) {
            t.check = toCheck.front();
            toCheck.pop_front();
        } else {
            return std::nullopt;
        }
        t.now = stamp();
        return t;
    }
    void perform(const Task& t, LookUps& known) {
        if (t.job.id)
            describe(t.job, t.now, known);
        else
            checkFile(t.check, t.now, known);
    }

    bool helpNext(u64 mine, LookUps& known) {
        std::optional<Task> task;
        {
            std::unique_lock lk(mu);
            if (run != mine) return false;
            describing = false;
            changed.notify_all();
            for (;;) {
                if (run != mine || stopping) return false;
                task = nextTask();
                if (task) break;
                if (toCheck.empty())
                    wakeHelper.wait(lk);
                else
                    wakeHelper.wait_for(lk, Clock(kLowBudgetPause));
            }
        }
        perform(*task, known);
        return true;
    }

    void startThreads(const std::shared_ptr<Impl>& self, u64 mine);

    // ================================================================ without threads
    // Something fails as it does on the threads: for want of memory, and only this one item is lost.
    template <class F>
    void attempt(F&& what) {
        try {
            what();
        } catch (const std::exception&) {
            std::lock_guard lk(mu);
            ++state.itemsFailed;
        }
    }
    bool step() {
        std::optional<Round> round;
        std::optional<Task> task;
        {
            std::lock_guard lk(mu);
            if (!started || stopping || cfg.ownThreads) return false;
            double due = 0;
            round = nextRound(due);
            if (!round) task = nextTask();
        }
        if (round) attempt([&] { perform(*round); });
        if (task) attempt([&] { perform(*task, stepping); });
        std::lock_guard lk(mu);
        recorderBusy = describing = false;
        return round || task;
    }
    // At the end: records what still waits, and writes it down, as the recorder's thread does.
    void drain() {
        for (bool last = false; !last;) {
            std::optional<Round> round;
            {
                std::lock_guard lk(mu);
                double due = 0;
                round = nextRound(due);
            }
            if (!round) return;   // (there always is one while the history is stopping)
            attempt([&] { perform(*round); });
            last = round->last;
        }
    }

    // Names the account a process runs as and works out what started it.
    void describe(const Job& job, const Stamp& since, LookUps& known) {
        ProcRecord r;
        Shared parent;
        HostedServices own, parents, creators;
        Sources from;
        {
            std::lock_guard lk(mu);
            const Shared cur = current(since) ? get(job.id) : nullptr;
            if (!cur) return;
            r = *cur;
            from = cfg.sources;
            // Which services a process hosts is known of the record, as of the latest sample. Of one
            // that has gone, the command line the service manager gave it still says.
            const auto servicesOf = [&](const Shared& p) -> HostedServices {
                if (!p) return nullptr;
                if (auto it = services.find(p->id); it != services.end()) return it->second;
                const std::wstring hosted = hist::hostedService(*p, get(p->parentId).get());
                return hosted.empty() ? nullptr : std::make_shared<const std::vector<std::wstring>>(size_t{1}, hosted);
            };
            if (auto it = services.find(r.id); it != services.end()) own = it->second;
            parent = get(r.parentId);
            parents = servicesOf(parent);
            if (r.creatorPid) creators = servicesOf(holderAt(r.creatorPid, r.start));
        }
        std::wstring account;
        if (!job.sid.empty()) account = from.account(job.sid);

        OriginFacts f;
        f.parent = parent.get();
        f.ownServices = own.get();
        f.parentServices = parents.get();
        f.creatorServices = creators.get();
        f.startup = &known.startup;
        f.tasks = &known.tasks;
        const hist::Broker broker =
            parent && !r.creatorPid ? hist::brokerOf(*parent, parents.get()) : hist::Broker::None;
        if (broker == hist::Broker::Shell)
            refresh(known.startup, known.startupAt, from.startupEntries, from.seconds, kEntriesMaxAge);
        if (broker == hist::Broker::TaskScheduler)
            refresh(known.tasks, known.tasksAt, from.scheduledTasks, from.seconds, kEntriesMaxAge);
        if (broker == hist::Broker::ComLauncher)
            // (the machine's registration: what a user registers is that user's to make up)
            if (const std::wstring app = hist::comAppId(r.commandLine); !app.empty())
                regReadString(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\AppID\\" + app).c_str(), nullptr, f.comClass,
                              KEY_WOW64_64KEY);
        ProcOrigin o = describeOrigin(r, f);
        // No task fits: one may have been registered since the list was read.
        if (broker == hist::Broker::TaskScheduler && o.target.empty() &&
            refresh(known.tasks, known.tasksAt, from.scheduledTasks, from.seconds, kTasksMinAge))
            o = describeOrigin(r, f);

        std::lock_guard lk(mu);
        if (!current(since)) return;
        if (!account.empty()) {
            if (accounts.size() >= kMostRemembered) accounts.clear();
            accounts[job.sid] = account;
            ProcRecord more;
            more.user = hist::cutText(account, hist::kNameChars);
            learn(job.id, more);
        }
        const Shared cur = get(job.id);   // (it may have ended meanwhile: that is kept)
        if (!cur || sameFacts(cur->origin, o)) return;
        ProcRecord described = *cur;
        described.origin = std::move(o);
        const std::string line = hist::originLine(described);
        commit(std::move(described), line, false);
    }

    // Reads a list again when it is older than `maxAge` seconds. False: it was not.
    static bool refresh(std::vector<StartupItem>& list, double& readAt,
                        const std::function<std::vector<StartupItem>()>& read, const std::function<double()>& seconds,
                        double maxAge) {
        if (seconds() - readAt <= maxAge) return false;
        list = read();
        readAt = seconds();
        return true;
    }

    // Looks at the program file of a process: who signed it, and its hash. That is done later than
    // the start, so it says something about the file that is there now.
    void checkFile(u64 id, const Stamp& since, LookUps& known) {
        std::wstring path;
        u64 start = 0;
        Sources from;
        {
            std::lock_guard lk(mu);
            const Shared cur = current(since) ? get(id) : nullptr;
            if (!cur || cur->path.empty() || cur->pathGuessed || cur->sign != SignState::Unknown) return;
            path = cur->path;
            start = cur->start;
            from = cfg.sources;
        }
        CheckedFile facts;
        const ProgramFile file = from.programFile(path);
        const bool fileChanged = file.there && file.changed > start;
        if (!file.there) {
            facts.sign = SignState::Error;   // the file is gone (or cannot be read): nothing to hash
        } else if (file.size > kLargestChecked) {
            return;
        } else if (const auto it = known.files.find(file.state); it != known.files.end()) {
            facts = it->second;
        } else {
            const auto over = [&] {
                std::lock_guard lk(mu);
                return stopping || !current(since);
            };
            facts = from.check(path, over);
            if (over()) return;   // (given up half-way: nothing is known)
            if (facts.sign == SignState::Unknown) facts.sign = SignState::Error;
            facts.signer = hist::cutText(std::move(facts.signer), hist::kNameChars);
            if (known.files.size() >= kMostRemembered) known.files.clear();
            // (a failure may be over the next time)
            if (!facts.sha256.empty() && facts.sign != SignState::Error) known.files.emplace(file.state, facts);
        }
        std::lock_guard lk(mu);
        const Shared cur = current(since) ? get(id) : nullptr;
        if (!cur) return;
        ProcRecord r = *cur;
        r.sign = facts.sign;
        r.signer = facts.signer;
        r.sha256 = facts.sha256;
        r.fileChanged = fileChanged;
        const std::string line = hist::fileLine(r);
        commit(std::move(r), line, false);
    }

    // ================================================================ starting over (mu held)
    // (The events that wait are not touched: see start() and clear().)
    void forget() noexcept {
        recs.clear();
        index.clear();
        byPid.clear();
        live.clear();
        carried.clear();
        missing.clear();
        services.clear();
        newborn.clear();
        toDescribe.clear();
        toCheck.clear();
        pending.clear();
        gap = false;
        ++epoch;
        rev.fetch_add(1);
    }

    // Takes over what the files hold. A process they never saw end may still be running: the first
    // sample tells.
    void adopt(hist::Loaded& loaded) {
        for (size_t i = 0; i < loaded.records.size(); ++i) {
            ProcRecord& r = loaded.records[i];
            const u64 id = r.id;
            const u32 pid = r.pid;
            const bool open = !r.isEnded();
            insert(std::make_shared<const ProcRecord>(std::move(r)));
            recs.back().piece = loaded.pieces[i];
            if (open) carried.emplace(pid, Carried{id, 0});
        }
    }
};

ProcessHistory::ProcessHistory() : impl_(std::make_shared<Impl>()) {}
ProcessHistory::~ProcessHistory() {
    stop();
}

void ProcessHistory::start(const Config& config, const EventTracer* tracer) {
    const std::shared_ptr<Impl> self = impl_;   // (stop() may give up waiting for this, and the history go away)
    Impl& d = *self;
    {
        std::lock_guard lk(d.mu);
        if (d.started || d.starting) return;
        d.starting = true;
        d.giveUpLoading = false;
        d.state.eventsLost = 0;
        d.clock = config.sources.seconds;   // (events are stamped by it from here on)
    }
    // Whatever happens below, somebody may be waiting in stop() for this to be over.
    const ScopeExit over{[&] {
        std::lock_guard lk(d.mu);
        d.starting = false;
        d.changed.notify_all();
    }};
    // Reading the files back can take seconds: not under the lock, which every sample needs. A
    // stop() that arrives meanwhile sets giveUpLoading and waits until this has returned.
    // The folder's lock is taken first, so that nobody writes to it while it is read.
    Config cfg = config;
    cfg.sources = complete(std::move(cfg.sources));
    std::shared_ptr<const Trace> trace = cfg.sources.trace;
    if (!trace && tracer) trace = std::make_shared<LiveTrace>(*tracer);
    std::shared_ptr<hist::Writer> writer;
    hist::Loaded loaded;
    std::wstring problem;
    try {
        if (!cfg.dir.empty() && !cfg.readOnly) {
            writer = std::make_shared<hist::Writer>();
            if (cfg.keepOnDisk || hist::folderExists(cfg.dir)) problem = writer->open(cfg.dir);
        }
        loaded = hist::loadFolder(cfg.dir, cfg.maxRecords, &d.giveUpLoading);
    } catch (const std::bad_alloc&) {
        loaded = {};
        loaded.result.problem = L"There was not enough memory to read the history files.";
    }

    const std::unique_lock files(d.fileMu, std::try_to_lock);
    if (files) d.batch.clear();   // (what an earlier run could not write belongs to that run)
    std::lock_guard lk(d.mu);
    if (d.giveUpLoading.load()) {
        d.dropEvents();
        return;
    }
    const u64 lostMeanwhile = d.state.eventsLost;   // (counted while the files were read)
    d.forget();   // what an earlier run recorded; the events that have arrived since this one began stay
    d.sampled = d.afresh = false;
    d.latestSample = 0;
    d.accounts.clear();
    d.cfg = std::move(cfg);
    d.trace = std::move(trace);
    d.tracer = tracer;
    d.stepping = {};
    d.writer = std::move(writer);
    d.unsaved = false;
    d.state = {};
    d.state.eventsLost = lostMeanwhile;
    d.state.otherWriter = d.writer && d.writer->busy();
    d.state.problem = problem;
    d.state.read = loaded.result;
    d.standing = loaded.result.problem;
    d.writingTo = hist::pieceKey(hist::dayOf(d.cfg.sources.now()), 0);
    d.carriedOver = 0;
    try {
        d.adopt(loaded);
    } catch (const std::bad_alloc&) {
        d.standing = L"There was not enough memory for all of the history.";
    }
    d.startedAt = d.seconds();
    d.nextSave = d.nextSweep = kNever;
    d.sweepDue = false;
    d.stopping = d.recorderBusy = d.describing = false;
    const u64 mine = ++d.run;
    d.started = true;
    d.recording = d.helping = true;
    d.recorderDone = d.helperDone = !d.cfg.ownThreads;
    d.state.saving = d.wantsDisk() && problem.empty();
    if (d.cfg.ownThreads) d.startThreads(self, mine);
}

// The two threads, or what goes without them. (mu held)
void ProcessHistory::Impl::startThreads(const std::shared_ptr<Impl>& self, u64 mine) {
    Impl& d = *this;
    try {
        d.recorder = std::thread([self, mine] { self->record(mine); });
    } catch (const std::system_error&) {
        // No thread to be had: the history then holds only what samples add, without origins, and
        // in memory - writing files on the sampler's thread would hold that up.
        d.recording = false;
        d.recorderDone = true;
        d.dropEvents();
        d.standing = L"Windows could not provide a thread: the history is kept in memory only, and without what "
                     L"started each process.";
    }
    try {
        if (d.recording)
            d.helper = std::thread([self, mine] { self->help(mine); });
        else
            d.helping = false;
    } catch (const std::system_error&) {
        d.helping = false;
        d.standing = L"Windows could not provide a thread: the history is kept without what started each process.";
    }
    if (!d.helping) d.helperDone = true;
    d.state.saving = d.state.saving && d.recording;
}

void ProcessHistory::start(const Config& config, EventTracer& tracer) {
    const std::shared_ptr<Impl> self = impl_;
    {
        std::lock_guard lk(self->mu);
        if (self->started || self->starting) return;
    }
    // (Before the files are read: the events that arrive meanwhile wait. The listener shares the
    // ownership of what it uses, because a call may be under way when it is taken away.)
    const bool listening = tracer.setProcessListener([self](const ProcLife& life) { self->arrived(life); });
    // Without its events the tracer is no source: that it runs would otherwise be taken to mean that
    // every start is seen.
    start(config, listening ? &tracer : nullptr);
    {
        std::lock_guard lk(self->mu);
        if (!listening) {
            if (self->started && !self->tracer && self->standing.empty())
                self->standing = L"Something else receives the process events of the kernel trace, so processes that "
                                 L"live only for a moment are missed.";
            return;
        }
        if (self->started && self->tracer == &tracer) {
            self->connected = &tracer;
            return;
        }
    }
    tracer.setProcessListener({});   // stop() came first
}

void ProcessHistory::stop() {
    Impl& d = *impl_;
    std::thread recorder, helper;
    EventTracer* connected = nullptr;
    bool recorderEnded = false, helperEnded = false;
    {
        std::unique_lock lk(d.mu);
        if (d.starting) {
            // start() is still reading the files on another thread: it is told to give up. (It looks
            // after every piece of a file; a disk that does not answer is not waited for.)
            d.giveUpLoading = true;
            d.changed.wait_for(lk, Clock(kStopPatience), [&] { return !d.starting; });
        }
        if (!d.started) return;
        if (d.stopping) {   // another thread is at it
            d.changed.wait_for(lk, Clock(2 * kStopPatience), [&] { return !d.started; });
            return;
        }
        d.stopping = true;
        d.stopBy = d.seconds() + kDrainPatience;
        d.wakeRecorder.notify_all();
        d.wakeHelper.notify_all();
        d.changed.notify_all();
        if (!d.cfg.ownThreads) {
            lk.unlock();
            d.drain();
            lk.lock();
        }
        d.changed.wait_for(lk, Clock(kStopPatience), [&] { return d.recorderDone && d.helperDone; });
        recorder = std::move(d.recorder);
        helper = std::move(d.helper);
        recorderEnded = d.recorderDone;
        helperEnded = d.helperDone;
        ++d.run;   // a thread that is still out sees, when it comes back, that it is over
        d.changed.wait(lk, [&] { return !d.traceInUse; });   // (it only looks something up)
        d.trace.reset();
        d.tracer = nullptr;
        connected = std::exchange(d.connected, nullptr);
        d.writer.reset();   // which gives the folder free, once nobody writes to it any more
        d.recording = d.helping = false;
        d.recorderDone = d.helperDone = true;
        d.state.saving = false;
        d.dropEvents();
        d.started = d.stopping = false;
        d.changed.notify_all();
    }
    if (connected) connected->setProcessListener({});
    // A thread in a call that does not come back shares the ownership of all it uses: it is left to
    // itself.
    if (recorder.joinable()) recorderEnded ? recorder.join() : recorder.detach();
    if (helper.joinable()) helperEnded ? helper.join() : helper.detach();
}

bool ProcessHistory::accepting() const {
    std::lock_guard lk(impl_->mu);
    return impl_->started && !impl_->stopping;
}

void ProcessHistory::configure(const Config& config) {
    Impl& d = *impl_;
    std::lock_guard lk(d.mu);
    const Config before = d.cfg;
    d.cfg = config;
    d.cfg.dir = before.dir;
    d.cfg.readOnly = before.readOnly;
    d.cfg.ownThreads = before.ownThreads;
    d.cfg.sources = before.sources;
    if (!d.started) return;
    if (d.cfg.checkFiles && !before.checkFiles)
        for (const auto& [pid, id] : d.live)
            d.checkLater(id);                                      // (those that are checked already are passed over)
    if (d.cfg.keepOnDisk && !before.keepOnDisk) d.writeAgain(0);   // what runs, and began while nothing was written
    if (!d.cfg.keepOnDisk) d.state.saving = false;
    d.trim();
    d.sweepDue = true;   // a shorter time to keep files applies now, not in an hour
    d.nextSave = kNever;
    d.wakeRecorder.notify_one();
}

ProcessHistory::Config ProcessHistory::config() const {
    std::lock_guard lk(impl_->mu);
    return impl_->cfg;
}

ProcessHistory::Status ProcessHistory::status() const {
    std::lock_guard lk(impl_->mu);
    Status s = impl_->state;
    if (s.problem.empty()) s.problem = impl_->standing;
    return s;
}

void ProcessHistory::onLife(const ProcLife& life) {
    impl_->arrived(life);
}

void ProcessHistory::onSnapshot(const Snapshot& snap) {
    if (!snap.valid) return;   // (it has no list of processes, which does not mean that there are none)
    Impl& d = *impl_;
    std::lock_guard lk(d.mu);
    if (!d.started || d.stopping) return;
    const bool first = !d.sampled;
    try {
        d.takeSample(snap, d.trace && d.trace->running());
    } catch (const std::bad_alloc&) {
        // Whatever was recorded of this sample stands; the next one does the rest. A record made
        // here may not have been written yet.
        ++d.state.itemsFailed;
        d.gap = true;
    }
    if (first) {   // events and imports may be waiting for it
        d.wakeRecorder.notify_one();
        d.changed.notify_all();
    }
}

u64 ProcessHistory::revision() const {
    return impl_->rev.load();
}

bool ProcessHistory::exactCapture() const {
    std::lock_guard lk(impl_->mu);
    const Trace* t = impl_->trace.get();
    return impl_->recording && t && t->running() && !impl_->state.eventsLost && !t->eventsLost();
}

size_t ProcessHistory::count() const {
    std::lock_guard lk(impl_->mu);
    return impl_->recs.size();
}

std::vector<ProcessHistory::Shared> ProcessHistory::snapshotRecords() const {
    std::vector<Shared> out;
    std::lock_guard lk(impl_->mu);
    out.reserve(impl_->recs.size());
    for (const Impl::Slot& s : impl_->recs)
        out.push_back(s.rec);
    return out;
}

ProcessHistory::Shared ProcessHistory::record(u64 id) const {
    std::lock_guard lk(impl_->mu);
    return impl_->get(id);
}

std::vector<AncestryStep> ProcessHistory::ancestry(u64 id) const {
    std::lock_guard lk(impl_->mu);
    // (the records stay: the lock is held)
    const auto find = [&](u64 wanted) -> const ProcRecord* {
        return impl_->get(wanted).get();
    };
    return hist::ancestryFrom(find(id), find);
}

std::vector<MotherGroup> ProcessHistory::mothers() const {
    const std::vector<Shared> records = snapshotRecords();
    u64 now = 0;
    {
        std::lock_guard lk(impl_->mu);
        now = impl_->cfg.sources.now ? impl_->cfg.sources.now() : nowFileTime();   // (it has none before start())
    }
    return historyMothers(records, now);
}

namespace {

// Takes the events of a recorded trace into the history, one by one and in order.
template <class Impl>
class TraceImport {
public:
    explicit TraceImport(Impl& history) : d_(history) {}
    size_t added() const { return added_; }

    // A process started, or was running when the trace began (`r.exact` tells). (mu held)
    void started(ProcRecord&& r) {
        const auto known = find(r);
        if (known) {
            const u64 id = known->id;
            if (!r.parentId) link(r);
            d_.learn(id, r);   // add what only the trace knows
            holds(r.pid, id);
            return;
        }
        r.id = recordId(r.start, r.pid);
        link(r);
        const u64 id = r.id;
        const u32 pid = r.pid;
        const std::string lines = hist::allLines(r);
        d_.commit(std::move(r), lines, true);
        holds(pid, id);
        d_.describeLater(id);
        ++added_;
    }

    void ended(const ProcLife& life) {
        const auto it = holder_.find(life.pid);
        if (it == holder_.end()) return;
        const u64 id = it->second;
        holder_.erase(it);
        d_.endRecord(id, EndKind::Exact, life.time, true, life.exitCode);
        if (auto owner = d_.live.find(life.pid); owner != d_.live.end() && owner->second == id) d_.live.erase(owner);
    }

    // The processes the trace never saw end: they run if the next sample finds them, and otherwise
    // ended at a time nobody saw.
    void finish() {
        const double now = d_.seconds();
        for (const auto& [pid, id] : holder_) {
            const auto r = d_.get(id);
            if (!r || r->isEnded() || d_.isCarried(pid, id)) continue;
            const auto live = d_.live.find(pid);
            if (live == d_.live.end())
                d_.carried.emplace(pid, typename Impl::Carried{id, now});
            else if (live->second != id)
                d_.endRecord(id, EndKind::NotSeen, 0);
        }
        d_.trim();
    }

private:
    // The same process may be known already: from a sample (its creation time and the event's time
    // differ slightly), or from an earlier import of the same trace.
    std::shared_ptr<const ProcRecord> find(const ProcRecord& r) const {
        if (auto same = d_.match(r.pid, r.start)) return same;
        if (auto same = d_.matchEvent(r.pid, r.start, 0, false)) return same;
        // One that was running already when the trace began is whoever had the id at that moment.
        return r.exact ? nullptr : d_.holderAt(r.pid, r.start);
    }

    // Its parent is whoever had that id at this point of the trace.
    void link(ProcRecord& r) const {
        std::shared_ptr<const ProcRecord> parent, creator;
        if (const auto it = holder_.find(r.ppid); it != holder_.end()) parent = d_.get(it->second);
        if (!parent) parent = d_.holderAt(r.ppid, r.start);
        if (parent && parent->id != recordId(r.start, r.pid)) {
            r.parentId = parent->id;
            r.parentStart = parent->start;
        }
        if (const auto it = holder_.find(r.creatorPid); r.creatorPid && it != holder_.end())
            creator = d_.get(it->second);
        if (creator) r.creatorName = creator->name;
    }

    // From here on this process has the id. Whoever had it has ended, without the trace saying when.
    void holds(u32 pid, u64 id) {
        const auto [it, isNew] = holder_.try_emplace(pid, id);
        if (isNew || it->second == id) return;
        const auto live = d_.live.find(pid);
        if (live == d_.live.end() || live->second != it->second) d_.endRecord(it->second, EndKind::NotSeen, 0);
        it->second = id;
    }

    Impl& d_;
    std::unordered_map<u32, u64> holder_;   // process id -> record, at the point reached in the trace
    size_t added_ = 0;
};

}   // namespace

bool ProcessHistory::importTrace(const std::vector<ProcLife>& lives, size_t& added) {
    added = 0;
    Impl& d = *impl_;
    try {
        Sources from;
        {
            std::unique_lock lk(d.mu);
            // Which of the processes from the files still run, the first sample tells.
            if (d.started && !d.sampled && !d.carried.empty())
                d.changed.wait_for(lk, Clock(kFirstSampleWait), [&] { return d.sampled || d.stopping || !d.started; });
            if (!d.started) return false;
            from = d.cfg.sources;
        }
        // What can be worked out without the lock: names for the accounts, the records themselves.
        struct Step {
            const ProcLife* life = nullptr;
            ProcRecord rec;   // (unless it is an end)
        };
        std::unordered_map<std::wstring, std::wstring> users;
        std::vector<Step> steps;
        steps.reserve(lives.size());
        for (const ProcLife& life : lives) {
            if (life.pid == 0) continue;
            Step step;
            step.life = &life;
            if (life.what != ProcLife::What::End) {
                ProcRecord& r = step.rec;
                r = recordOf(life);
                r.exact = life.what == ProcLife::What::Start;
                r.fromBoot = true;
                if (!life.userSid.empty()) {
                    auto [it, isNew] = users.try_emplace(life.userSid);
                    if (isNew) it->second = from.account(life.userSid);
                    r.user = it->second;
                }
                setProgram(r, life.imagePath, life.imageName);
            }
            steps.push_back(std::move(step));
        }

        // A few at a time: the sampler and the window need the lock as well.
        TraceImport<Impl> import(d);
        std::optional<u64> epoch;
        for (size_t at = 0;;) {
            std::lock_guard lk(d.mu);
            if (!d.started || d.stopping ||
                (d.cfg.keepOnDisk && !d.cfg.dir.empty() && !d.cfg.readOnly && !d.state.saving))
                return false;
            if (!epoch) epoch = d.epoch;
            if (*epoch != d.epoch) return true;   // everything was forgotten meanwhile, and so is this
            for (size_t n = 0; n < kImportBatch && at < steps.size(); ++n, ++at) {
                if (steps[at].life->what == ProcLife::What::End)
                    import.ended(*steps[at].life);
                else
                    import.started(std::move(steps[at].rec));
            }
            added = import.added();
            if (at < steps.size()) continue;
            import.finish();
            return true;
        }
    } catch (const std::bad_alloc&) {
        return false;
    }
}

std::wstring ProcessHistory::clear() {
    Impl& d = *impl_;
    // Whoever is writing finishes first, so that nothing that is forgotten here is written after.
    std::unique_lock files(d.fileMu, Clock(kClearPatience));
    if (!files) return L"The history files are in use. Nothing was cleared.";
    std::shared_ptr<hist::Writer> w;
    std::wstring dir;
    {
        std::lock_guard lk(d.mu);
        if (!d.started) return L"The process history is not running. Nothing was cleared.";
        w = d.writer;
        dir = d.cfg.dir;
    }
    if (!w && !dir.empty()) return L"This copy only reads the history files in " + dir + L". Nothing was cleared.";
    if (w && !w->isOpen() && hist::folderExists(dir))
        if (std::wstring problem = w->open(dir); !problem.empty()) return problem + L" Nothing was cleared.";
    {
        std::lock_guard lk(d.mu);
        d.forget();
        d.dropEvents();
        d.afresh = true;   // what runs now is written down again by the next sample
        d.batch.clear();
        d.unsaved = false;
    }
    std::wstring problem;
    if (w)
        for (const std::wstring& name : w->removeAll())
            problem += (problem.empty() ? L"These history files could not be deleted: " : L", ") + name;
    return problem;
}

bool ProcessHistory::step() {
    return impl_->step();
}

bool ProcessHistory::flush() {
    Impl& d = *impl_;
    {
        std::unique_lock lk(d.mu);
        if (!d.started) return false;
        ++d.flushing;
        d.wakeRecorder.notify_one();
        const auto quiet = [&] {
            return !d.started || (d.events.empty() && !d.recorderBusy && d.toDescribe.empty() && !d.describing);
        };
        bool idle = false;
        if (d.cfg.ownThreads) {
            idle = d.changed.wait_for(lk, Clock(kFlushPatience), quiet);
        } else {   // everything that is due; what waits for a later time still waits then
            lk.unlock();
            while (d.step()) {}
            lk.lock();
            idle = quiet();
        }
        --d.flushing;
        if (!idle || !d.started) return false;
        const bool meantForFiles = d.cfg.keepOnDisk && !d.cfg.readOnly && !d.cfg.dir.empty();
        if (meantForFiles && !d.recording) return false;
    }
    return d.saveLines(true, kFlushPatience);
}

}   // namespace tw
