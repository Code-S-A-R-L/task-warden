#include "core/resilience_resources.h"

#include <malloc.h>   // _resetstkoflw

#include <new>

#include "core/resilience.h"

namespace tw {

namespace {

// ================================================================ memory
// Three megabytes: given back when an allocation fails, so that it can be tried again; and should the
// program have to go on as the rescue console, lent to that for the kernel's list of processes (see
// takeMemoryReserve), which then needs nothing from a Windows that has nothing to give.
constexpr SIZE_T kReserveBytes = 3 * 1024 * 1024;
constexpr u64 kEmergencyMs = 30000;
std::atomic<void*> g_reserve{nullptr};
std::atomic<u64> g_emergencyAt{0};

// Called by operator new when an allocation fails. Giving the reserve back lets the allocation be
// tried again; with nothing left to give, the allocation fails and its caller copes.
void onOutOfMemory() {
    g_emergencyAt.store(GetTickCount64() | 1);
    if (releaseMemoryReserve()) return;
    throw std::bad_alloc();
}

// ================================================================ stepping back
// Judged by what this program does itself: the processor time its threads have had, and their heartbeats.
// How busy the machine is does not come into it - on one that something else has taken over, our threads
// get less, and look calmer.
//   - A thread that takes all the time there is and has stopped reporting is in a loop it does not get out
//     of: the process steps back at once.
//   - One that goes on reporting is at work (a window drawn in software while somebody holds Page Down, on a
//     machine they are trying to save), and is let be for much longer. So is a thread that has never reported:
//     it is still starting, or does not know how.
//   - All threads together must not take more than a share of the machine for long, whichever they are: that
//     also covers the ones Windows runs our callbacks on, which are never registered here.
constexpr DWORD kLookEveryMs = 2000;
// of one processor. A thread that ever waits for something stays well below
constexpr u32 kBusyPct = 90;
constexpr int kSilentLooks = 2;          // so many looks in a row, busy and without a heartbeat: a loop
constexpr int kBusyLooks = 15;           // so many in a row, busy at all: too long, whatever it is doing
constexpr u32 kProcessPct = 150;         // of one processor, for the whole process,
constexpr u32 kMachinePct = 50;          // or this much of all processors, whichever is less:
constexpr int kProcessLooks = 3;         // so many looks in a row above that
constexpr u64 kFirstRestMs = 4 * 1000;   // how long the process stays back, the first time ...
// ... doubled every time it happens again. Never longer than this, whatever the reason
constexpr u64 kLongestRestMs = 30 * 1000;
constexpr u64 kForgivenMs = 10 * 60 * 1000;   // ... and from the beginning after it has gone well for so long

// The part of what is known about a thread that the thread itself uses.
struct Pulse {
    std::atomic<u32> beats{0};
    // the process has stepped back because of this thread, which had stopped reporting
    std::atomic<bool> looping{false};
};
// The processor time of something at the last look.
struct Meter {
    u64 at = 0;    // when that look began (GetTickCount64)
    u64 cpu = 0;   // in 100 ns

    // Per cent of one processor since the last look. The time counts from the beginning of that look to the
    // end of this one: should the thread that looks have been held up in between, it is never less than the
    // time in which so much can have been used.
    template <class Read>
    u64 since(Read read) {
        const u64 began = GetTickCount64(), now = read(), elapsedMs = std::max<u64>(GetTickCount64() - at, 1);
        const u64 usedMs = (now - std::min(now, cpu)) / 10000;
        at = began;
        cpu = now;
        return usedMs * 100 / elapsedMs;
    }
};
struct WatchedThread {
    HANDLE thread = nullptr;
    Pulse* pulse = nullptr;   // lives as long as the entry, and that as long as the thread
    bool urgent = false;      // runs above every ordinary thread (see setThreadRole)
    Meter meter;
    u32 beats = 0;   // how often it had reported at the last look
    int busyLooks = 0, silentLooks = 0;
};
struct Watch {
    std::mutex mu;   // for everything below
    std::vector<WatchedThread> threads;
    Meter process;
    int processLooks = 0;        // in a row in which all threads together took too much
    u64 until = 0;               // when the process comes forward again at the latest (GetTickCount64)
    u64 restMs = kFirstRestMs;   // how long it stays back the next time
};
Watch& watch() {
    static Watch& w = *new Watch;   // never destroyed: threads use it to the very end
    return w;
}
std::atomic<bool> g_watching{false};
std::atomic<bool> g_steppedBack{false};
thread_local Pulse* t_pulse = nullptr;   // of this thread, when it is watched

u64 cpuOf(HANDLE thread) {
    FILETIME created, exited, kernel, user;
    return GetThreadTimes(thread, &created, &exited, &kernel, &user) ? fileTimeToU64(kernel) + fileTimeToU64(user) : 0;
}
u64 cpuOfProcess() {
    FILETIME created, exited, kernel, user;
    return GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)
               ? fileTimeToU64(kernel) + fileTimeToU64(user)
               : 0;
}

void watchThisThread(bool urgent) {
    if (!g_watching.load() || t_pulse) return;
    WatchedThread t;
    t.urgent = urgent;
    const HANDLE me = GetCurrentProcess();
    if (!DuplicateHandle(me, GetCurrentThread(), me, &t.thread,
                         SYNCHRONIZE | THREAD_SET_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0))
        return;
    t.meter.since([&t] { return cpuOf(t.thread); });
    std::unique_ptr<Pulse> pulse(new (std::nothrow) Pulse);
    t.pulse = pulse.get();
    Watch& w = watch();
    std::lock_guard lk(w.mu);
    try {
        if (t.pulse) w.threads.push_back(t);
    } catch (const std::bad_alloc&) {
        t.pulse = nullptr;
    }
    if (t.pulse)
        t_pulse = pulse.release();
    else
        CloseHandle(t.thread);   // not watched
}

// A thread that has ended needs no watching. (Nobody uses its pulse any more either: only it did.)
bool forgetEnded(const WatchedThread& t) {
    if (WaitForSingleObject(t.thread, 0) != WAIT_OBJECT_0) return false;
    CloseHandle(t.thread);
    delete t.pulse;
    return true;
}

// Looks at everything once, and counts. (w.mu held.)
void look(Watch& w) {
    std::erase_if(w.threads, forgetEnded);
    for (WatchedThread& t : w.threads) {
        const bool busy = t.meter.since([&t] { return cpuOf(t.thread); }) >= kBusyPct;
        const u32 beats = t.pulse->beats.load(std::memory_order_relaxed);
        const bool silent = beats && beats == t.beats;
        t.beats = beats;
        t.busyLooks = busy ? t.busyLooks + 1 : 0;
        t.silentLooks = busy && silent ? t.silentLooks + 1 : 0;
    }
    const u64 most = std::min<u64>(kProcessPct, (u64)kMachinePct *
                                                    std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
    w.processLooks = w.process.since(cpuOfProcess) > most ? w.processLooks + 1 : 0;
}
bool inLoop(const WatchedThread& t) {
    return t.silentLooks >= kSilentLooks;
}
bool runsTooLong(const WatchedThread& t) {
    return t.busyLooks >= kBusyLooks;
}

// The process down among ordinary programs. An urgent thread that is itself the reason goes with it; the
// others keep their place, so that the window still answers. (w.mu held.)
void stepBack(Watch& w, u64 now, bool loop) {
    if (loop) {
        w.until = now + kLongestRestMs;   // it comes forward sooner: with that thread's next heartbeat
    } else {
        if (now > w.until + kForgivenMs) w.restMs = kFirstRestMs;
        w.until = now + w.restMs;
        w.restMs = std::min(w.restMs * 2, kLongestRestMs);
    }
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    for (const WatchedThread& t : w.threads) {
        if (inLoop(t)) t.pulse->looping.store(true);
        if (t.urgent && (inLoop(t) || runsTooLong(t))) SetThreadPriority(t.thread, THREAD_PRIORITY_NORMAL);
    }
    g_steppedBack.store(true);
}

// Back in front, and the counting begins anew. (w.mu held.)
void comeForward(Watch& w) {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    for (WatchedThread& t : w.threads) {
        if (t.urgent) SetThreadPriority(t.thread, THREAD_PRIORITY_TIME_CRITICAL);
        t.pulse->looping.store(false);
        t.busyLooks = t.silentLooks = 0;
    }
    w.processLooks = 0;
    g_steppedBack.store(false);
}

DWORD WINAPI watchThread(void*) {
    Watch& w = watch();
    for (;;) {
        Sleep(kLookEveryMs);
        std::lock_guard lk(w.mu);
        look(w);
        const u64 now = GetTickCount64();
        if (g_steppedBack.load()) {
            if (now >= w.until) comeForward(w);
            continue;
        }
        const bool loop = std::any_of(w.threads.begin(), w.threads.end(), inLoop);
        if (loop || w.processLooks >= kProcessLooks || std::any_of(w.threads.begin(), w.threads.end(), runsTooLong))
            stepBack(w, now, loop);
    }
}

void startWatching() {
    if (g_watching.exchange(true)) return;
    {
        Watch& w = watch();
        std::lock_guard lk(w.mu);
        w.process.since(cpuOfProcess);
    }
    const Handle thread(
        CreateThread(nullptr, 64 * 1024, watchThread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!thread) {
        g_watching.store(false);
        return;
    }
    // (it must get its turn when one of the others takes them all)
    SetThreadPriority(thread.get(), THREAD_PRIORITY_TIME_CRITICAL);
    SetThreadDescription(thread.get(), L"" TW_PRODUCT_NAME L" priority watch");
}

}   // namespace

void armMemoryReserve() {
    if (g_reserve.load()) return;
    void* block = VirtualAlloc(nullptr, kReserveBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void* expected = nullptr;
    if (block && !g_reserve.compare_exchange_strong(expected, block)) VirtualFree(block, 0, MEM_RELEASE);
}

bool releaseMemoryReserve() noexcept {
    void* const block = g_reserve.exchange(nullptr);
    if (!block) return false;
    VirtualFree(block, 0, MEM_RELEASE);
    return true;
}

void* takeMemoryReserve(size_t& bytes) {
    void* const block = g_reserve.exchange(nullptr);
    bytes = block ? kReserveBytes : 0;
    return block;
}

void giveBackUnusedMemory() {
    HEAP_OPTIMIZE_RESOURCES_INFORMATION all{};
    all.Version = HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION;
    // (no heap named: every heap of the process)
    HeapSetInformation(nullptr, HeapOptimizeResources, &all, sizeof(all));
}

bool memoryEmergency() {
    const u64 at = g_emergencyAt.load(std::memory_order_relaxed);
    return at && GetTickCount64() - at < kEmergencyMs;
}

bool steppedBack() {
    return g_steppedBack.load(std::memory_order_relaxed);
}

void heartbeat() {
    Pulse* const mine = t_pulse;
    if (!mine) return;
    mine->beats.fetch_add(1, std::memory_order_relaxed);
    if (!mine->looping.load(std::memory_order_relaxed)) return;
    // It was taken for a thread that does not come back from what it does, and here it is.
    Watch& w = watch();
    std::lock_guard lk(w.mu);
    mine->looping.store(false);
    const bool others =
        std::any_of(w.threads.begin(), w.threads.end(), [](const WatchedThread& t) { return t.pulse->looping.load(); });
    if (g_steppedBack.load() && !others) comeForward(w);
}

void stayInFront() {
    if (!g_watching.load()) return;   // (a program that has claimed nothing has no place to take)
    // The process first, without waiting for the lock: whoever holds that may be one of the threads that do
    // not get their turn as long as the process is back.
    if (g_steppedBack.load()) SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    Watch& w = watch();
    std::lock_guard lk(w.mu);
    w.until = 0;   // being called is no repeat of anything
    w.restMs = kFirstRestMs;
    comeForward(w);
}

void claimResources() {
    HANDLE me = GetCurrentProcess();
    // High priority for the whole process, as the original Task Manager has it - and not only for
    // the threads the user sees. Every thread here shares locks with the window thread (the heap,
    // the DLL loader). A background thread that is starved by a busy machine while it holds one of
    // those would stall the window thread behind it, however urgent that thread is itself (measured:
    // 16 seconds to open a window with every processor taken by high-priority work). At High, no
    // ordinary or high-priority program can starve any of our threads. That is a claim for threads
    // that mostly sleep; startWatching() sees to it that it is given up when one does not.
    SetPriorityClass(me, HIGH_PRIORITY_CLASS);
    // Keep the core of the program in physical memory. When Windows is paging itself to death, a
    // task manager whose own pages have to come back from a thrashing disk is no help.
    enablePrivilege(SE_INC_WORKING_SET_NAME);
    SetProcessWorkingSetSizeEx(me, 16 * 1024 * 1024, 1024 * 1024 * 1024,
                               QUOTA_LIMITS_HARDWS_MIN_ENABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE);
    MEMORY_PRIORITY_INFORMATION memPriority{MEMORY_PRIORITY_NORMAL};
    SetProcessInformation(me, ProcessMemoryPriority, &memPriority, sizeof(memPriority));
    armMemoryReserve();
    std::set_new_handler(onOutOfMemory);
    startWatching();
}

// Commits the calling thread's stack down to `bytes` below where it stands, by touching it once, a
// page at a time from the top (each touch moves the guard page one down, as ordinary growth does).
// A stack grows by a page whenever a call goes deeper than any before it, and that page needs memory
// which Windows does not have when it is out of it: the thread then ends with a stack overflow in the
// middle of ordinary work. The threads that have to stay alive take what they will need while it is
// there. Should even that be refused, the thread carries on with the stack it has.
#ifdef __SANITIZE_ADDRESS__
__declspec(no_sanitize_address)   // (it writes where nothing is, on purpose)
#endif
__declspec(noinline) void
commitStackAhead(size_t bytes) {
    constexpr ULONG_PTR kPage = 4096;
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    volatile char here = 0;
    const ULONG_PTR top = reinterpret_cast<ULONG_PTR>(&here) & ~(kPage - 1);
    // Never into the last eighth of the stack: that is where the room for reporting an overflow lies.
    const ULONG_PTR floor = low + (high - low) / 8 + kPage;
    const ULONG_PTR target = std::max(floor, top > bytes ? top - bytes : floor);
    __try {
        for (ULONG_PTR page = top - kPage; page >= target && page < top; page -= kPage)
            *reinterpret_cast<volatile char*>(page) = 0;
    } __except (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW ? EXCEPTION_EXECUTE_HANDLER
                                                               : EXCEPTION_CONTINUE_SEARCH) {
        _resetstkoflw();   // (puts the guard page back, so that a later overflow is one again)
    }
}

void setThreadRole(ThreadRole role) {
    guardThreadStack();
    // What these two are seen to use in ordinary work, and some more. (Every other thread has what the
    // program gives all of them from their start: 64 KB, see /STACK in CMakeLists.txt.)
    if (role == ThreadRole::Interactive)
        commitStackAhead(256 * 1024);
    else if (role == ThreadRole::Sampler)
        commitStackAhead(128 * 1024);
    // The threads that keep the window alive run above every program that is not real-time: a runaway
    // process, even a high-priority one, cannot starve the tool meant to stop it.
    // Lanes that fetch nice-to-have details stay at the process's own (High) level. Deliberately not
    // lower: see claimResources. The heavy optional work pauses by itself when the machine is short
    // of capacity (see core/resilience_budget.h).
    const bool urgent = role != ThreadRole::Background;
    SetThreadPriority(GetCurrentThread(), urgent ? THREAD_PRIORITY_TIME_CRITICAL : THREAD_PRIORITY_NORMAL);
    watchThisThread(urgent);
}

void setInteractive(bool visible) {
    if (visible) stayInFront();
    // On screen: never let Windows slow us down to save power. Hidden: let it.
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = visible ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    state.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

}   // namespace tw
