// Tests for the sampler (core/process_sampler.cpp) on a computer that is made up: a list of processes as
// the kernel would write it, a clock that goes when the test says so, and figures of four processors. No
// real process is asked anything. (What the sampler makes of the real computer is in process_test.)
#include "fake_process_list.h"
#include "harness.h"

#include "core/process.h"

#include <cmath>

using namespace tests;

namespace {

constexpr u64 kSecond = 10'000'000;                                                // in the kernel's unit of time
constexpr u32 kFirst = 0xFFFFE000, kSecondPid = 0xFFFFE004, kThird = 0xFFFFE008;   // above any id Windows hands out
constexpr u32 kProcessors = 4;

// What a sample is made of, set by the test before each one.
struct MadeUp final : SampleSource {
    double now = 1000;
    std::unique_ptr<FakeList> list = std::make_unique<FakeList>();
    bool noList = false, longFormDamaged = false;
    int longAsked = 0, shortAsked = 0, opened = 0;
    std::vector<AppWindow> windows;
    float interrupts = 0;

    // Begins another list, with the two processes that are always there.
    void begin() {
        list = std::make_unique<FakeList>();
        const size_t idle = list->add(kPidIdle, kProcessors, L"");
        for (u32 i = 0; i < kProcessors; ++i)
            list->thread(idle, i).ThreadState = nt::ThreadStateRunning;
        list->add(kPidSystem, 2, L"System");
    }

    double seconds() override { return now; }
    bool processList(bool longForm, std::vector<u8>& out, size_t& bytes) override {
        ++(longForm ? longAsked : shortAsked);
        bytes = 0;
        // (The lists here have the short form of the thread entries.)
        if (noList || (longForm && !longFormDamaged)) return false;
        list->copyTo(out);
        bytes = out.size();
        return true;
    }
    void systemFigures(SystemStats& stats, double) override {
        stats.cpu.coreUsage.assign(kProcessors, 0.f);
        stats.cpu.dpcPct = interrupts;
    }
    Handle openProcess(u32, bool& full) override {
        ++opened;
        full = false;
        return {};
    }
    std::wstring imageName(u32) override { return {}; }
    void forEachAppWindow(const std::function<void(AppWindow&&)>& fn) override {
        for (const AppWindow& w : windows)
            fn(AppWindow(w));
    }
};

struct Counters {
    u64 user = 0, kernel = 0;    // 100 ns
    u64 read = 0, written = 0;   // bytes
    u32 faults = 0, hardFaults = 0;
    u32 handles = 0;
    u64 workingSet = 0;
};
// Returns where the entry is in the list.
size_t add(MadeUp& pc, u32 pid, u64 created, const wchar_t* name, const Counters& c, u32 threads = 1, u32 parent = 0) {
    const size_t at = pc.list->add(pid, threads, name, 1, static_cast<i64>(created));
    nt::SystemProcessInfo& p = pc.list->entry(at);
    p.UserTime.QuadPart = static_cast<LONGLONG>(c.user);
    p.KernelTime.QuadPart = static_cast<LONGLONG>(c.kernel);
    p.ReadTransferCount.QuadPart = static_cast<LONGLONG>(c.read);
    p.WriteTransferCount.QuadPart = static_cast<LONGLONG>(c.written);
    p.PageFaultCount = c.faults;
    p.HardFaultCount = c.hardFaults;
    p.HandleCount = c.handles;
    p.WorkingSetSize = c.workingSet;
    p.InheritedFromUniqueProcessId = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(parent));
    for (u32 i = 0; i < threads; ++i) {
        nt::SystemThreadInfo& t = pc.list->thread(at, i);
        t.ThreadState = nt::ThreadStateWaiting;
        t.Client.UniqueThread = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(pid + 1 + i));
        t.StartAddress = reinterpret_cast<PVOID>(static_cast<ULONG_PTR>(0x1000 + i));
    }
    return at;
}

bool close(float got, double wanted) {
    return std::abs(got - wanted) <= 0.001 * std::max(1.0, std::abs(wanted));
}

struct Sampling {
    std::shared_ptr<MadeUp> pc = std::make_shared<MadeUp>();
    Sampler sampler{SamplerOptions{.lookups = false, .source = pc}};
    std::shared_ptr<const Snapshot> after(double seconds) {
        pc->now += seconds;
        return sampler.sample();
    }
};

void testFirstSample() {
    Sampling s;
    s.pc->begin();
    s.pc->interrupts = 3;
    add(*s.pc, kFirst, 5000, L"first.exe", {.user = 7 * kSecond, .read = 1000, .handles = 11, .workingSet = 4096}, 2);
    add(*s.pc, kSecondPid, 6000, L"second.exe", {.handles = 22}, 1, kFirst);
    const auto snap = s.after(0);
    const ProcRow *first = snap->find(kFirst), *second = snap->find(kSecondPid);
    if (!CHECK(snap->valid && first && second)) return;
    CHECK(first->id->name == L"first.exe" && first->id->createTime == 5000 && first->id->session == 1 &&
          first->userTime == 7 * kSecond && first->workingSet == 4096);
    // there is nothing to compare with yet
    CHECK(first->cpu == 0 && first->ioReadRate == 0 && snap->interval == 0 && snap->exited.empty());
    // it was there before, and may not be opened
    CHECK(first->id->firstSeen == 0 && (first->flags & PF_NoAccess) && first->id->path.empty());
    CHECK(snap->parentOf(*second) == first && snap->parentOf(*first) == nullptr);
    CHECK(snap->totals.processes == 4 && snap->totals.handles == 33 && snap->totals.threads == kProcessors + 2 + 2 + 1);
    const ProcRow* interrupts = snap->find(kPidInterrupts);
    CHECK(interrupts && close(interrupts->cpu, 3) && (interrupts->flags & PF_Pseudo));
    CHECK(std::is_sorted(snap->procs.begin(), snap->procs.end(),
                         [](const ProcRow& a, const ProcRow& b) { return a.pid() < b.pid(); }));
    CHECK(s.pc->opened == 2);   // the idle process and System are known without asking
}

void testRates() {
    Sampling s;
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe",
        {.user = 7 * kSecond,
         .kernel = kSecond,
         .read = 1000,
         .written = 500,
         .faults = 0xFFFFFFF0u,
         .hardFaults = 10});
    s.after(0);
    // Two seconds later: one second of processor time in the program and half a second in the kernel, of the
    // eight that four processors have in two; two megabytes read; the counter of page faults has gone round.
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe",
        {.user = 8 * kSecond,
         .kernel = kSecond + kSecond / 2,
         .read = 1000 + 2'000'000,
         .written = 500,
         .faults = 0x10,
         .hardFaults = 14});
    const auto second = s.after(2);
    const ProcRow* p = second->find(kFirst);
    if (!CHECK(p)) return;
    expect(close(p->cpu, 100.0 * 1.5 / 8) && close(p->cpuKernel, 100.0 * 0.5 / 8),
           L"processor time as a part of what all processors have",
           format(L"%g %%, %g %% in the kernel", p->cpu, p->cpuKernel));
    expect(close(p->ioReadRate, 1'000'000) && p->ioWriteRate == 0, L"bytes per second",
           format(L"%g, %g", p->ioReadRate, p->ioWriteRate));
    expect(close(p->pageFaultsPerSec, 16) && close(p->hardFaultsPerSec, 2), L"a counter of 32 bits that has gone round",
           format(L"%g, %g", p->pageFaultsPerSec, p->hardFaultsPerSec));
    CHECK(close(static_cast<float>(second->interval), 2));

    // Too soon for rates: those of before are repeated, and the next ones are worked out over all of the time.
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe",
        {.user = 9 * kSecond,
         .kernel = kSecond + kSecond / 2,
         .read = 2'001'000,
         .written = 500,
         .faults = 0x10,
         .hardFaults = 14});
    const auto soon = s.after(0.05);
    const ProcRow* repeated = soon->find(kFirst);
    CHECK(repeated && repeated->cpu == p->cpu && repeated->ioReadRate == p->ioReadRate &&
          repeated->userTime == 9 * kSecond);
    const auto later = s.after(0.95);
    const ProcRow* over = later->find(kFirst);
    expect(over && close(over->cpu, 100.0 * 1 / 4) && over->ioReadRate == 0, L"after a sample that came too soon",
           over ? format(L"%g %%", over->cpu) : L"");

    // A counter that has gone back says nothing, and nothing is more than everything.
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe", {.user = 900 * kSecond, .kernel = 0, .read = 5, .written = 500});
    const auto odd = s.after(1);
    const ProcRow* p3 = odd->find(kFirst);
    CHECK(p3 && p3->cpuKernel == 0 && p3->cpu == 100 && p3->ioReadRate == 0);
}

void testEnds() {
    Sampling s;
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe", {.handles = 1});
    add(*s.pc, kSecondPid, 6000, L"second.exe", {.user = kSecond, .handles = 7});
    s.after(0);
    // The second has gone, and there is another one.
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe", {.handles = 2});
    add(*s.pc, kThird, 9000, L"third.exe", {.user = 5 * kSecond});
    const auto snap = s.after(1);
    CHECK(!snap->find(kSecondPid) && snap->exited.size() == 1);
    if (snap->exited.size() == 1) {
        const ProcRow& gone = snap->exited[0];
        // as it was seen last
        CHECK(gone.ref() == ProcRef(kSecondPid, 6000) && gone.handles == 7 && gone.userTime == kSecond &&
              !gone.hasExitCode);
    }
    const ProcRow* fresh = snap->find(kThird);
    // what it used before anybody looked is no rate
    CHECK(fresh && fresh->cpu == 0 && fresh->id->firstSeen == s.pc->now);
    CHECK(s.after(1)->exited.empty());   // reported once
}

// Windows gives the id of a process that has ended to another one, sometimes between two samples.
void testReusedId() {
    Sampling s;
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"old.exe", {.user = 100 * kSecond, .read = 5'000'000});
    const auto before = s.after(0);
    const std::shared_ptr<const ProcIdentity> old = before->find(kFirst)->id;
    s.pc->begin();
    add(*s.pc, kFirst, 8000, L"new.exe", {.user = 101 * kSecond, .read = 6'000'000});
    add(*s.pc, kSecondPid, 4000, L"older child.exe", {}, 1, kFirst);
    const auto snap = s.after(1);
    const ProcRow* now = snap->find(kFirst);
    if (!CHECK(now)) return;
    CHECK(now->id->name == L"new.exe" && now->id->createTime == 8000 && now->ref() != ProcRef(kFirst, 5000));
    expect(now->cpu == 0 && now->ioReadRate == 0, L"it is not measured against the process that had the id before",
           format(L"%g %%, %g bytes a second", now->cpu, now->ioReadRate));
    CHECK(snap->exited.size() == 1 && snap->exited[0].ref() == ProcRef(kFirst, 5000) &&
          snap->exited[0].id->name == L"old.exe");
    CHECK(old->name == L"old.exe" && old->createTime == 5000);   // what an earlier snapshot holds does not change
    // whoever has its parent's id now was started after it
    CHECK(snap->parentOf(*snap->find(kSecondPid)) == nullptr);
    // And from here on it has rates of its own.
    s.pc->begin();
    add(*s.pc, kFirst, 8000, L"new.exe", {.user = 103 * kSecond, .read = 6'000'000});
    const auto next = s.after(1);
    CHECK(next->find(kFirst) && close(next->find(kFirst)->cpu, 50));
}

// Half a list would make the other half look ended.
void testLostSamples() {
    Sampling s;
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe", {.user = kSecond});
    s.after(0);
    s.pc->noList = true;
    const auto none = s.after(1);
    CHECK(!none->valid && none->procs.empty() && none->monotonic == s.pc->now);
    s.pc->noList = false;
    s.pc->begin();
    const size_t at = add(*s.pc, kFirst, 5000, L"first.exe", {.user = 2 * kSecond});
    s.pc->list->entry(at).NumberOfThreads = 100000;   // more than there is room for
    CHECK(!s.after(1)->valid);
    s.pc->begin();
    add(*s.pc, kFirst, 5000, L"first.exe", {.user = 4 * kSecond});
    const auto snap = s.after(1);
    CHECK(snap->valid && snap->skipped == 2 && snap->exited.empty());
    expect(close(snap->find(kFirst)->cpu, 100.0 * 3 / (3 * 4)), L"the rate is worked out over the time it really took",
           format(L"%g %%", snap->find(kFirst)->cpu));
    CHECK(s.after(1)->skipped == 0);

    // The long form of the list in a layout nobody knows: one sample is lost, and it is not asked for again.
    Sampling other;
    other.pc->longFormDamaged = true;
    other.pc->begin();
    add(*other.pc, kFirst, 5000, L"first.exe", {}, 3);
    CHECK(!other.after(0)->valid && other.pc->longAsked == 1 && other.pc->shortAsked == 0);
    CHECK(other.after(1)->valid && other.after(1)->valid && other.pc->longAsked == 1 && other.pc->shortAsked == 2);
}

void testThreadsAndWindows() {
    Sampling s;
    const auto fill = [&](u64 cpu, u32 switches) {
        s.pc->begin();
        const size_t at = add(*s.pc, kFirst, 5000, L"first.exe", {}, 3);
        s.pc->list->thread(at, 0).ThreadState = nt::ThreadStateReady;
        s.pc->list->thread(at, 1).ThreadState = nt::ThreadStateRunning;
        s.pc->list->thread(at, 1).UserTime.QuadPart = static_cast<LONGLONG>(cpu);
        s.pc->list->thread(at, 1).ContextSwitches = switches;
        const size_t still = add(*s.pc, kSecondPid, 6000, L"second.exe", {}, 2);
        for (u32 i = 0; i < 2; ++i)
            s.pc->list->thread(still, i).WaitReason = nt::WaitReasonSuspended;
    };
    s.sampler.setDetailPid(kFirst);
    // (names of windows, nothing more)
    const HWND front = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(0x10)),
               behind = reinterpret_cast<HWND>(static_cast<ULONG_PTR>(0x20));
    s.pc->windows = {{front, kFirst, L"In front", false}, {behind, kFirst, L"Behind it", true}};
    fill(0, 0xFFFFFFFFu);
    const auto first = s.after(0);
    const ProcRow *shown = first->find(kFirst), *still = first->find(kSecondPid);
    if (!CHECK(shown && still)) return;
    CHECK((still->flags & PF_Suspended) && !(shown->flags & PF_Suspended));
    // two want a processor, and one of them is taken to be the one that takes the sample
    CHECK(first->totals.runnableThreads == 1);
    CHECK((shown->flags & PF_HasWindow) && (shown->flags & PF_NotResponding) && shown->kind == ProcKind::App);
    CHECK(shown->mainWindow == front && shown->windowTitle && *shown->windowTitle == L"In front");
    CHECK(still->kind == ProcKind::Background && !still->windowTitle && !still->threadRows);

    fill(kSecond, 9);
    const auto second = s.after(1);
    const ProcRow* p = second->find(kFirst);
    if (!CHECK(p && p->threadRows && p->threadRows->size() == 3)) return;
    const ThreadRow& busy = (*p->threadRows)[1];
    expect(close(busy.cpu, 25) && close(busy.contextSwitchesPerSec, 10) && busy.startAddress == 0x1001,
           L"what a thread has used", format(L"%g %%, %g switches a second", busy.cpu, busy.contextSwitchesPerSec));
    CHECK((*p->threadRows)[0].cpu == 0 && p->windowTitle == shown->windowTitle);   // (the same text is not kept twice)

    s.pc->windows.clear();
    s.sampler.setDetailPid(0);
    fill(kSecond, 9);
    const auto third = s.after(1);
    CHECK(third->find(kFirst) && !(third->find(kFirst)->flags & PF_HasWindow) &&
          third->find(kFirst)->kind == ProcKind::Background && !third->find(kFirst)->threadRows);
}

// What the kernel trace says goes to the process it is about, and to no later one with its id.
void testTraceTotals() {
    Sampling s;
    std::unordered_map<u32, TraceIo> totals;
    s.sampler.setTraceIoSource([&](std::unordered_map<u32, TraceIo>& out) {
        out = totals;
        return true;
    });
    const u64 old = 100 * kSecond, fresh = 200 * kSecond;
    s.pc->begin();
    add(*s.pc, kFirst, old, L"first.exe", {});
    totals[kFirst].started = old;
    totals[kFirst].netSent = 1000;
    s.after(0);
    totals[kFirst].netSent = 5000;
    const auto snap = s.after(2);
    const ProcRow* p = snap->find(kFirst);
    CHECK(p && p->hasTraceIo && p->netSent == 5000 && close(p->netSendRate, 2000));
    s.pc->begin();
    add(*s.pc, kFirst, fresh, L"another.exe", {});
    const auto reused = s.after(1);
    // the trace has not heard of it yet
    CHECK(reused->find(kFirst) && reused->find(kFirst)->netSent == 0 && reused->find(kFirst)->netSendRate == 0);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"sampler_test",
                    {{L"first", L"the first sample", testFirstSample},
                     {L"rates", L"counters into rates", testRates},
                     {L"ends", L"processes that end and begin", testEnds},
                     {L"reused-id", L"an id that belongs to another process a sample later", testReusedId},
                     {L"lost", L"samples that bring no list, or half of one", testLostSamples},
                     {L"threads", L"threads and windows", testThreadsAndWindows},
                     {L"trace", L"what the kernel trace adds", testTraceTotals}});
}
