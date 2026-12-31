// The names of the objects behind handles, and the watchdog that makes it safe to ask for them.
//
// The kernel answers "what is this file called?" only when it can take the file object's lock, and
// a thread that waits for data on a synchronous pipe holds that lock for as long as it waits. The
// question - and even closing the last handle - then blocks, and nothing can interrupt it. So every
// question about a file is asked on a thread that nobody has to wait for (FileNameResolver).
//
// Used by the handle scan (procdetail_handles.cpp) and the search for job names
// (procdetail_jobs.cpp). What scans share with each other is handed to them (HandleScanParts), so
// that a test can start from nothing, use other timings, or ask a question that never returns.
#pragma once

#include "core/procdetail_internal.h"

#include <condition_variable>

namespace tw::procdetail {

// ---------------------------------------------------------------- one object
constexpr u32 kTypeLimit = 256;   // the kernel keeps an object's type index in one byte

// Type index (and, on request, type name) of the object behind a handle; 0 on failure. Never blocks.
u32 objectTypeIndex(HANDLE handle, std::wstring* name = nullptr);

// NtQueryObject(ObjectNameInformation) into `buffer`, which is enlarged as needed. May block for
// good when the object is a file. objectNameIn() reads the name out of a successful answer.
NTSTATUS queryObjectName(HANDLE handle, std::vector<u8>& buffer) noexcept;
std::wstring_view objectNameIn(const std::vector<u8>& buffer);

// Closes a handle on a thread that has nothing else to do. When there is none to be had the handle
// is left open: losing one handle is better than a thread stuck for good.
void closeElsewhere(HANDLE handle) noexcept;

// Our own duplicate of a handle found in another process. By the time it is made, the handle value
// may stand for something else than was listed, and closing what turns out to be a busy file can
// block: until it is known to be harmless it is not closed on the thread that owns it.
class Duplicate {
public:
    Duplicate() = default;
    Duplicate(HANDLE source, u64 value, ACCESS_MASK access);
    Duplicate(Duplicate&& o) noexcept : handle_(std::exchange(o.handle_, nullptr)), harmless_(o.harmless_) {}
    Duplicate& operator=(Duplicate&& o) noexcept;
    ~Duplicate() { close(); }
    explicit operator bool() const { return handle_ != nullptr; }
    HANDLE get() const { return handle_; }
    HANDLE release() { return std::exchange(handle_, nullptr); }
    void setHarmless() { harmless_ = true; }

private:
    void close();
    HANDLE handle_ = nullptr;
    bool harmless_ = false;
};

// Object type names by type index: read from the kernel once, completed by what scans come across.
class TypeTable {
public:
    std::vector<std::wstring> names();   // tries again to load them as long as that has not worked
    void remember(u32 index, const std::wstring& name);

private:
    bool load();
    std::mutex mu_;
    std::vector<std::wstring> names_;
    bool loaded_ = false;
};

// ---------------------------------------------------------------- questions that did not come back
struct HungKey {
    u32 pid = 0;
    u32 access = 0;
    u64 created = 0;   // of the process: another one with the same number starts afresh
    u64 handle = 0;
    bool operator==(const HungKey&) const = default;
};

// Handles whose name query has not come back: parked by a scan in progress, or abandoned for good.
// Every scan skips them until the query returns, which keeps the number of stuck threads close to
// the number of hung handles on the system no matter how often or how concurrently scans run.
class HungRegistry {
public:
    // `localDup`: our duplicate, still open inside the waiting thread. `asked`: when the query
    // began (monotonicSeconds).
    void add(const HungKey& key, u64 localDup, double asked);
    void remove(const HungKey& key, u64 localDup);
    // Waits for a query of another scan that is not `patience` seconds old yet: most of those are
    // only slow, and their handle is not to be missing here for that. Also true for our own
    // duplicates of such handles, which a scan of this process would otherwise query (and get
    // stuck on) all over again.
    bool isStuck(const HungKey& key, double patience);
    size_t size() const { return size_.load(); }

private:
    struct Entry {
        HungKey key;
        u64 localDup;
        double asked;
    };
    std::mutex mu_;
    std::condition_variable answered_;
    std::vector<Entry> entries_;
    std::atomic<size_t> size_{0};
};

// A healthy query takes microseconds; one that takes longer is almost always about a file whose
// lock is held by a pending synchronous read, and may never come back.
struct NameTimings {
    // either side polls for this long before it sleeps: a round trip through an event costs more
    // than the usual answer
    double spin = 0.000020;
    double grace = 0.002;         // how long the scan itself waits for one name
    double shortGrace = 0.0005;   // ... once it has already parked `manyParked` queries
    size_t manyParked = 32;
    double hungAfter = 0.200;        // a parked query is given up as hung after this long
    double proneHungAfter = 0.050;   // ... or this long for access masks typical of blocked pipe ends
    double workerStart = 5.0;        // a new worker thread that is not running by then is given up
    // this many stuck threads, of all scans together, before hang-prone handles are skipped
    // outright
    size_t maxStuckProne = 128;
    size_t maxStuck = 512;   // ... and before no file name is asked for at all
};

using NameQuery = NTSTATUS (*)(HANDLE handle, std::vector<u8>& buffer);

// ---------------------------------------------------------------- the watchdog
class NameWorker;

// Asks for the names of files on a thread of its own. A query that does not answer within the grace
// period is parked on its thread while the scan carries on with a fresh one; settle() later
// collects the parked ones that did answer and abandons the rest (those threads end by themselves
// if the query ever returns). Use from one thread.
class FileNameResolver {
public:
    enum class Result { Done, Parked };

    FileNameResolver(std::shared_ptr<HungRegistry> registry, const NameTimings& timings, NameQuery query);
    FileNameResolver(const FileNameResolver&) = delete;
    FileNameResolver& operator=(const FileNameResolver&) = delete;
    ~FileNameResolver();

    // Whether this handle may be asked about: not while an earlier question about it hangs, nor when
    // too many do. Gives a question that another scan has just asked the time to be answered.
    bool mayAsk(const HungKey& key);
    // Must have succeeded before query(): the worker is what closes the duplicate safely. A
    // failure is final for this resolver.
    bool ensureWorker() noexcept;
    // Takes `dup` over. `token` is handed back by settle() if the query gets parked.
    Result query(Duplicate&& dup, const HungKey& key, size_t token, std::wstring& name);
    // Waits for each parked query until its deadline, then calls onResult(token, name); there is no
    // name when the query had to be abandoned (an empty one: the file has none, or none for us).
    void settle(const std::function<void(size_t token, std::optional<std::wstring> name)>& onResult);

private:
    struct Parked {
        std::shared_ptr<NameWorker> worker;
        double deadline;
        size_t token;
    };
    double patienceFor(const HungKey& key) const;   // how old a query may get before it counts as hung
    bool awaitAnswer(NameWorker& w, const std::atomic<bool>& flag, double deadline);
    static std::optional<std::wstring> conclude(Parked& p);

    const std::shared_ptr<HungRegistry> registry_;
    const NameTimings timings_;
    const NameQuery query_;
    const Handle timer_;   // finer than the clock interrupt; empty where Windows has none like it
    std::shared_ptr<NameWorker> worker_;
    std::vector<Parked> parked_;
    size_t settled_ = 0;
    bool noWorker_ = false;
};

// ---------------------------------------------------------------- what scans share
struct HandleScanParts {
    std::shared_ptr<TypeTable> types;
    std::shared_ptr<HungRegistry> hung;
    NameTimings timings;
    NameQuery query = &queryObjectName;
};
// The set that enumHandles() uses: one for the whole process.
const HandleScanParts& sharedScanParts();
InspectResult enumHandlesWith(const HandleScanParts& parts, const HandleQuery& q, std::vector<HandleInfo>& out);

}   // namespace tw::procdetail
