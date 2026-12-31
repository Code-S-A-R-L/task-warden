// Object names and types, and the watchdog around asking for the names of files: see procdetail_names.h.
#include "core/procdetail_names.h"

namespace tw::procdetail {

namespace {
constexpr size_t kNameBufferBytes = 0x10800;   // UNICODE_STRING header + the longest possible name
constexpr size_t kNameFirstTryBytes = 0x400;
constexpr size_t kTypeListBytes = 0x8000;   // the list of all object types takes about 10 KB
constexpr int kTypeListAttempts = 6;        // each with twice the room

unsigned __stdcall closeThread(void* handle) {
    introduceThread(L"" TW_PRODUCT_NAME L" handle closer");
    CloseHandle(handle);
    return 0;
}

// Masks that pipe ends, and handles used only for waiting, are opened with: the ones a query is most
// likely to hang on. Only a hint (such a query gets less patience, and is the first to be left out
// when many are stuck); a handle with any other mask is asked about on the same watchdog.
bool isHangProneAccess(u32 access) {
    constexpr u32 kDuplexPipe = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
    constexpr u32 kPipeReadEnd = FILE_GENERIC_READ | FILE_WRITE_ATTRIBUTES;   // what CreatePipe gives the reader
    constexpr u32 kInboundPipe = FILE_GENERIC_READ | FILE_CREATE_PIPE_INSTANCE;
    constexpr u32 kWaitOnly = SYNCHRONIZE;
    static_assert(kDuplexPipe == 0x0012019F && kPipeReadEnd == 0x00120189 && kInboundPipe == 0x0012008D &&
                  kWaitOnly == 0x00100000);
    return access == kDuplexPipe || access == (kDuplexPipe | WRITE_OWNER) || access == kPipeReadEnd ||
           access == kInboundPipe || access == kWaitOnly;
}

// Polls `flag` for a moment; false when it did not turn true.
bool spinFor(double seconds, const std::atomic<bool>& flag) {
    const double until = monotonicSeconds() + seconds;
    do {
        for (int i = 0; i < 16; ++i) {
            if (flag.load()) return true;
            YieldProcessor();
        }
    } while (monotonicSeconds() < until);
    return flag.load();
}
}   // namespace

// ================================================================ one object
u32 objectTypeIndex(HANDLE handle, std::wstring* name) {
    alignas(ULONG_PTR) u8 buf[768];   // OBJECT_TYPE_INFORMATION followed by the type name
    ULONG len = 0;
    if (!nt::ok(nt::NtQueryObject(handle, nt::ObjectTypeInformation, buf, sizeof(buf), &len))) return 0;
    const auto* info = reinterpret_cast<const nt::ObjectTypeInfo*>(buf);
    if (name) name->assign(info->TypeName.view());
    return info->TypeIndex;
}

// The kernel probes and mirrors the whole output buffer on every call, so start small and only
// retry at full size on demand. (That also keeps a thread that is stuck in here for good small.)
NTSTATUS queryObjectName(HANDLE handle, std::vector<u8>& buffer) noexcept {
    try {
        if (buffer.size() < kNameFirstTryBytes) buffer.resize(kNameFirstTryBytes);
        ULONG len = 0;
        const NTSTATUS st =
            nt::NtQueryObject(handle, nt::ObjectNameInformation, buffer.data(), (ULONG)kNameFirstTryBytes, &len);
        if (!nt::bufferTooSmall(st)) return st;
        if (buffer.size() < kNameBufferBytes) buffer.resize(kNameBufferBytes);
        return nt::NtQueryObject(handle, nt::ObjectNameInformation, buffer.data(), (ULONG)kNameBufferBytes, &len);
    } catch (const std::bad_alloc&) {
        return nt::kStatusNoMemory;
    }
}

std::wstring_view objectNameIn(const std::vector<u8>& buffer) {
    return buffer.size() < sizeof(nt::UStr) ? std::wstring_view()
                                            : reinterpret_cast<const nt::UStr*>(buffer.data())->view();
}

void closeElsewhere(HANDLE handle) noexcept {
    startDetachedThread(&closeThread, handle);
}

Duplicate::Duplicate(HANDLE source, u64 value, ACCESS_MASK access) {
    if (!source ||
        !nt::ok(nt::NtDuplicateObject(source, (HANDLE)(ULONG_PTR)value, GetCurrentProcess(), &handle_, access, 0, 0)))
        handle_ = nullptr;
}

Duplicate& Duplicate::operator=(Duplicate&& o) noexcept {
    if (this != &o) {
        close();
        handle_ = std::exchange(o.handle_, nullptr);
        harmless_ = o.harmless_;
    }
    return *this;
}

void Duplicate::close() {
    if (!handle_) return;
    if (harmless_)
        CloseHandle(handle_);
    else
        closeElsewhere(handle_);
    handle_ = nullptr;
}

// ================================================================ type names
std::vector<std::wstring> TypeTable::names() {
    std::lock_guard lk(mu_);
    if (!loaded_) loaded_ = load();
    return names_;
}

void TypeTable::remember(u32 index, const std::wstring& name) {
    if (!index || index >= kTypeLimit) return;
    std::lock_guard lk(mu_);
    if (names_.size() <= index) names_.resize((size_t)index + 1);
    names_[index] = name;
}

bool TypeTable::load() {
    std::vector<u8> buf(kTypeListBytes);
    NTSTATUS st = nt::kStatusInfoLengthMismatch;
    for (int attempt = 0; attempt < kTypeListAttempts && nt::bufferTooSmall(st); ++attempt) {
        if (attempt) buf.resize(buf.size() * 2);
        ULONG need = 0;
        st = nt::NtQueryObject(nullptr, nt::ObjectTypesInformation, buf.data(), (ULONG)buf.size(), &need);
    }
    if (!nt::ok(st)) return false;
    // A count, then each type followed by its name, all of it aligned to the size of a pointer.
    const ULONG count = *reinterpret_cast<const ULONG*>(buf.data());
    const ULONG_PTR begin = reinterpret_cast<ULONG_PTR>(buf.data());
    size_t at = sizeof(ULONG_PTR);
    for (ULONG i = 0; i < count && buf.size() - at >= sizeof(nt::ObjectTypeInfo); ++i) {
        const auto* t = reinterpret_cast<const nt::ObjectTypeInfo*>(buf.data() + at);
        const ULONG_PTR text = reinterpret_cast<ULONG_PTR>(t->TypeName.Buffer);
        if (text < begin || text - begin > buf.size() || t->TypeName.Length > buf.size() - (text - begin)) break;
        if (t->TypeIndex) {
            if (names_.size() <= t->TypeIndex) names_.resize((size_t)t->TypeIndex + 1);
            names_[t->TypeIndex].assign(t->TypeName.view());
        }
        const size_t nameBytes = (t->TypeName.MaximumLength + sizeof(ULONG_PTR) - 1) & ~(sizeof(ULONG_PTR) - 1);
        at = std::min(buf.size(), at + sizeof(nt::ObjectTypeInfo) + nameBytes);
    }
    return true;
}

// ================================================================ questions that did not come back
void HungRegistry::add(const HungKey& key, u64 localDup, double asked) {
    std::lock_guard lk(mu_);
    entries_.push_back({key, localDup, asked});
    size_.store(entries_.size());
}

void HungRegistry::remove(const HungKey& key, u64 localDup) {
    if (!size_.load()) return;   // (the usual case: called after every query)
    {
        std::lock_guard lk(mu_);
        if (!std::erase_if(entries_, [&](const Entry& e) { return e.key == key && e.localDup == localDup; })) return;
        size_.store(entries_.size());
    }
    answered_.notify_all();
}

bool HungRegistry::isStuck(const HungKey& key, double patience) {
    if (!size_.load()) return false;
    const bool ours = key.pid == GetCurrentProcessId();
    std::unique_lock lk(mu_);
    for (;;) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) {
            return e.key == key || (ours && key.handle == e.localDup);
        });
        if (it == entries_.end()) return false;
        const double left = it->asked + patience - monotonicSeconds();
        if (left <= 0) return true;
        answered_.wait_for(lk, std::chrono::duration<double>(left));
    }
}

// ================================================================ the watchdog
// Runs one name query at a time on its own thread. The thread owns the duplicate from the moment it
// is posted, because both NtQueryObject and the final close can block on a busy synchronous file object.
class NameWorker {
public:
    NameWorker(std::shared_ptr<HungRegistry> registry, NameQuery query, double spin)
        : registry_(std::move(registry)), query_(query), spin_(spin) {}

    Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    // set after `started` or `ready` turned true (possibly long ago: look at them)
    Handle done{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> started{false};   // the thread is up and running
    std::atomic<bool> posted{false};    // a job is waiting to be picked up
    std::atomic<bool> ready{false};     // the current job's result can be read; turns true under `mu`
    std::mutex mu;                      // makes "answered" versus "abandoned" a single decision
    bool abandoned = false;             // guarded by `mu`: nobody waits for the current job any more
    HANDLE target = nullptr;            // the job: set before `posted`
    HungKey key;
    NTSTATUS status = 0;   // the answer: valid once `ready`
    std::vector<u8> buffer;

    std::wstring result() const { return nt::ok(status) ? std::wstring(objectNameIn(buffer)) : std::wstring(); }

    // called when no job is posted, or the last one has been given up or answered: the thread ends
    // after it
    void release() {
        quit_.store(true);
        SetEvent(wake.get());
    }

    void run() {
        started.store(true);
        SetEvent(done.get());
        for (;;) {
            while (!posted.load() && !quit_.load())
                if (!spinFor(spin_, posted)) WaitForSingleObject(wake.get(), INFINITE);
            if (!posted.exchange(false)) return;   // told to quit
            const HANDLE file = target;
            const u64 fileNumber = (u64)(ULONG_PTR)file;   // what the query is known by after the handle is closed
            const HungKey asked = key;
            status = query_(file, buffer);
            CloseHandle(file);
            bool nobodyWaits;
            {
                std::lock_guard lk(mu);
                nobodyWaits = abandoned;
                // (from here on the next job may be posted: nothing of this one is touched any
                // more)
                if (!nobodyWaits) ready.store(true);
            }
            SetEvent(done.get());
            registry_->remove(asked, fileNumber);   // if the query was parked: others may ask about the handle again
            if (nobodyWaits) return;
        }
    }

private:
    const std::shared_ptr<HungRegistry> registry_;
    const NameQuery query_;
    const double spin_;
    std::atomic<bool> quit_{false};
};

FileNameResolver::FileNameResolver(std::shared_ptr<HungRegistry> registry, const NameTimings& timings, NameQuery query)
    : registry_(std::move(registry)), timings_(timings), query_(query),
      timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_MODIFY_STATE | SYNCHRONIZE)) {}

FileNameResolver::~FileNameResolver() {
    if (worker_) worker_->release();
    for (; settled_ < parked_.size(); ++settled_)
        conclude(parked_[settled_]);
}

bool FileNameResolver::mayAsk(const HungKey& key) {
    const size_t stuck = registry_->size();
    if (stuck >= timings_.maxStuck || (stuck >= timings_.maxStuckProne && isHangProneAccess(key.access))) return false;
    return !registry_->isStuck(key, patienceFor(key));
}

double FileNameResolver::patienceFor(const HungKey& key) const {
    return isHangProneAccess(key.access) ? timings_.proneHungAfter : timings_.hungAfter;
}

bool FileNameResolver::ensureWorker() noexcept {
    if (worker_) return true;
    if (noWorker_) return false;
    noWorker_ = true;   // (an attempt can take seconds: one failure is enough for a scan)
    try {
        parked_.reserve(parked_.size() + 1);   // so that parking a query cannot fail
        auto w = std::make_shared<NameWorker>(registry_, query_, timings_.spin);
        if (!w->wake || !w->done) return false;
        if (!startDetached<NameWorker>(w, L"" TW_PRODUCT_NAME L" name query", [](NameWorker& worker) { worker.run(); }))
            return false;
        // Thread start-up (it can queue behind the loader lock) must not eat into a query's grace period.
        if (!awaitAnswer(*w, w->started, monotonicSeconds() + timings_.workerStart)) {
            w->release();
            return false;
        }
        worker_ = std::move(w);
        noWorker_ = false;
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

// Waits until `flag` of the worker is true, or until the deadline. Polls for a moment first: a
// healthy query answers within microseconds. Then it sleeps, on a timer that is finer than the
// clock interrupt (15.6 ms by default), without which a grace period of a millisecond or two would
// mean nothing.
bool FileNameResolver::awaitAnswer(NameWorker& w, const std::atomic<bool>& flag, double deadline) {
    if (spinFor(timings_.spin, flag)) return true;
    while (!flag.load()) {
        const double left = deadline - monotonicSeconds();
        if (left <= 0) return false;
        const DWORD ms = (DWORD)(left * 1000.0) + 1;
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(left * 1e7) - 1;   // from now, in 100 ns units
        const HANDLE either[] = {w.done.get(), timer_.get()};
        if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE))
            WaitForMultipleObjects(2, either, FALSE, ms);
        else
            WaitForSingleObject(w.done.get(), ms);
    }
    return true;
}

FileNameResolver::Result FileNameResolver::query(Duplicate&& dup, const HungKey& key, size_t token,
                                                 std::wstring& name) {
    NameWorker& w = *worker_;
    const HANDLE file = dup.release();
    w.target = file;
    w.key = key;
    w.ready.store(false);
    const double start = monotonicSeconds();
    w.posted.store(true);
    SetEvent(w.wake.get());
    if (awaitAnswer(w, w.ready,
                    start + (parked_.size() < timings_.manyParked ? timings_.grace : timings_.shortGrace))) {
        name = w.result();
        return Result::Done;
    }
    parked_.push_back({std::move(worker_), start + patienceFor(key), token});
    registry_->add(key, (u64)(ULONG_PTR)file, start);   // other scans should not pile onto it meanwhile
    // The worker takes the entry out after it has answered. It may have done both just before the entry was made.
    if (parked_.back().worker->ready.load()) registry_->remove(key, (u64)(ULONG_PTR)file);
    return Result::Parked;
}

void FileNameResolver::settle(const std::function<void(size_t token, std::optional<std::wstring> name)>& onResult) {
    for (; settled_ < parked_.size(); ++settled_) {
        Parked& p = parked_[settled_];
        awaitAnswer(*p.worker, p.worker->ready, p.deadline);
        onResult(p.token, conclude(p));
    }
}

// Final verdict on a parked query: take its result or abandon it. Safe to repeat for the same entry.
std::optional<std::wstring> FileNameResolver::conclude(Parked& p) {
    NameWorker& w = *p.worker;
    {
        std::lock_guard lk(w.mu);
        if (!w.ready.load()) {
            w.abandoned = true;   // the worker drops the registry entry if it ever returns
            return std::nullopt;
        }
    }
    w.release();
    return w.result();
}

// Threads that nobody waits for use both parts: detached scans, and workers stuck in the kernel.
// They must be there for as long as the process is, so they are never destroyed.
const HandleScanParts& sharedScanParts() {
    static const HandleScanParts* const parts =
        new HandleScanParts{std::make_shared<TypeTable>(), std::make_shared<HungRegistry>()};
    return *parts;
}

}   // namespace tw::procdetail
