// Tests for core/resilience and its parts: how much the program allows itself by the state of the
// machine, the note a crash leaves for the next copy, and the watch that takes the program's high
// priority away from a thread that does not come back.
//
// (That a copy that crashes is followed by another one takes the real program: tools\tests\rescue-tests.ps1.)
#include "harness.h"

#include "core/hardening.h"
#include "core/resilience.h"
#include "hooks/core_faults.h"

using namespace tests;

namespace {

constexpr u64 MB = 1024 * 1024, GB = 1024 * MB;

// ---------------------------------------------------------------- the budget
void testBudgetLevels() {
    // What each level stands for is explained beside the numbers in core/resilience_budget.cpp. They
    // are written out again here, so that nobody changes one by accident.
    const struct {
        const wchar_t* what;
        double memory;
        u64 free, limit;
        double cpu;
        bool emergency;
        Budget wanted;
    } cases[] = {
        {L"plenty of everything", 50, 90 * GB, 100 * GB, 10, false, Budget::Full},
        {L"memory just below 80 %", 79.9, 90 * GB, 100 * GB, 10, false, Budget::Full},
        {L"memory at 80 %", 80, 90 * GB, 100 * GB, 10, false, Budget::Normal},
        {L"memory just below 95 %", 94.9, 90 * GB, 100 * GB, 10, false, Budget::Normal},
        {L"memory at 95 %", 95, 90 * GB, 100 * GB, 10, false, Budget::Lean},
        {L"memory full", 100, 90 * GB, 100 * GB, 10, false, Budget::Lean},
        {L"processors just below 60 %", 50, 90 * GB, 100 * GB, 59.9, false, Budget::Full},
        {L"processors at 60 %", 50, 90 * GB, 100 * GB, 60, false, Budget::Normal},
        {L"a load above 100 %", 50, 90 * GB, 100 * GB, 250, false, Budget::Normal},
        {L"just above 15 % of the commit limit free", 50, 15 * GB + MB, 100 * GB, 10, false, Budget::Full},
        {L"15 % free", 50, 15 * GB, 100 * GB, 10, false, Budget::Normal},
        {L"4 % free", 50, 4 * GB, 100 * GB, 10, false, Budget::Normal},
        {L"just below 4 % free", 50, 4 * GB - MB, 100 * GB, 10, false, Budget::Lean},
        {L"512 MB free of 8 GB", 50, 512 * MB, 8 * GB, 10, false, Budget::Normal},
        {L"just below 512 MB free of 8 GB", 50, 512 * MB - 1, 8 * GB, 10, false, Budget::Lean},
        {L"64 MB free", 50, 64 * MB, 8 * GB, 10, false, Budget::Lean},
        {L"just below 64 MB free", 50, 64 * MB - 1, 8 * GB, 10, false, Budget::Survival},
        {L"nothing free", 50, 0, 8 * GB, 10, false, Budget::Survival},
        {L"an allocation of our own has failed", 50, 90 * GB, 100 * GB, 10, true, Budget::Survival},
        // Without a limit neither of the two commit figures says anything.
        {L"no commit limit known", 50, 0, 0, 10, false, Budget::Full},
        {L"no commit limit known, and memory at 95 %", 95, 0, 0, 10, false, Budget::Lean},
        {L"no commit limit known, and an allocation has failed", 50, 0, 0, 10, true, Budget::Survival},
    };
    for (const auto& c : cases) {
        const Budget got = budgetFor(c.memory, c.free, c.limit, c.cpu, c.emergency);
        expect(got == c.wanted, std::wstring(c.what) + L": " + budgetName(c.wanted), budgetName(got));
    }
}

void testBudgetSteps() {
    const auto after = [](BudgetSteps& steps, Budget wanted, int updates) {
        for (int i = 0; i < updates; ++i)
            steps.next(wanted);
        return steps.level;
    };
    BudgetSteps steps;
    CHECK(steps.level == Budget::Normal);
    // the fifth in a row
    CHECK(after(steps, Budget::Full, 4) == Budget::Normal && after(steps, Budget::Full, 1) == Budget::Full);
    // down at once, all the way
    CHECK(after(steps, Budget::Survival, 1) == Budget::Survival);
    // and up one level at a time
    CHECK(after(steps, Budget::Full, 4) == Budget::Survival && after(steps, Budget::Full, 1) == Budget::Lean);
    CHECK(after(steps, Budget::Full, 5) == Budget::Normal && after(steps, Budget::Full, 5) == Budget::Full);
    // One update that is no better begins the count anew: a machine at a threshold does not flap.
    CHECK(after(steps, Budget::Lean, 1) == Budget::Lean);
    for (int i = 0; i < 20; ++i) {
        after(steps, Budget::Normal, 4);
        after(steps, Budget::Lean, 1);
    }
    CHECK(steps.level == Budget::Lean);

    // What a test asks for holds until it lets go again.
    for (int level = 0; level <= 3; ++level) {
        hooks::forceBudget(level);
        expect(budget() == static_cast<Budget>(level) && *budgetName(budget()),
               format(L"level %d can be forced", level), budgetName(budget()));
    }
    hooks::forceBudget(99);
    CHECK(budget() == Budget::Full);
    hooks::forceBudget(-1);
    const Budget now = updateBudget(50, 90 * GB, 100 * GB, 10);
    CHECK(now == Budget::Normal && budget() == now);
    CHECK(updateBudget(96, 90 * GB, 100 * GB, 10) == Budget::Lean && budget() == Budget::Lean);
}

// ---------------------------------------------------------------- the note of a crash
// The file lies in a folder of the user's, so that any program can have written it.
void testCrashNote() {
    const std::wstring dir = appDataDir(), file = dir + L"\\last-crash.txt";
    if (!CHECK(containsI(dir, kPrefix))) return;   // the sandbox of this program, not anybody's settings
    const auto left = [&](const std::string& bytes) {
        writeFile(file, bytes);
        const std::wstring note = takeCrashNote();
        expect(!fileExists(file), L"the note is taken once", note);
        return note;
    };
    const auto wide = [](const std::wstring& text) {
        return std::string(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
    };
    DeleteFileW(file.c_str());
    CHECK(takeCrashNote().empty());   // nothing happened
    CHECK(left(wide(L"The previous copy ended: 0xC0000005")) == L"The previous copy ended: 0xC0000005");
    CHECK(left(wide(L"\xFEFFwith a mark in front")) == L"with a mark in front");
    CHECK(left("").empty() && left("x").empty());
    CHECK(left(wide(std::wstring(L"up to\0here", 10))) == L"up to");
    // The first line is what is shown (under it are the callers, for whoever looks for the cause), without
    // anything that a console or a window would take for an order.
    CHECK(left(wide(L"a\x1B[2J tab\tand orders\r\ncalled from program+0x1234, +0x5678")) == L"a[2J taband orders");
    CHECK(left(wide(L"one\ntwo")) == L"one" && left(wide(L"\r\nonly a second line")).empty());
    const std::wstring longNote = left(wide(std::wstring(100000, L'n')));
    expect(longNote.size() < 300 && !longNote.empty() && longNote.find_first_not_of(L'n') == std::wstring::npos,
           L"of a very long one only the beginning is read", format(L"%zu characters", longNote.size()));
    // Another file under that name is not read, and stays.
    const TempFolder elsewhere(L"elsewhere");
    writeFile(elsewhere.file(L"precious.txt"), wide(L"not for you"));
    if (CreateHardLinkW(file.c_str(), elsewhere.file(L"precious.txt").c_str(), nullptr))
        CHECK(takeCrashNote().empty() && fileExists(elsewhere.file(L"precious.txt")));
    else
        skip(L"a second name of another file", errorMessage(GetLastError()));
    DeleteFileW(file.c_str());
}

// ---------------------------------------------------------------- stepping back
u64 cpuOfThisThread() {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)
               ? fileTimeToU64(kernel) + fileTimeToU64(user)
               : 0;
}

// Keeps a processor busy until `done`, at most for so many seconds. How much of one it had, in per cent.
double spin(double seconds, bool reporting, const std::function<bool()>& done) {
    const double from = monotonicSeconds();
    const u64 cpu = cpuOfThisThread();
    volatile u32 x = 0;
    while (monotonicSeconds() - from < seconds && !done()) {
        for (int i = 0; i < 200000; ++i)
            x = x * 3 + 1;
        if (reporting) heartbeat();
    }
    return static_cast<double>(cpuOfThisThread() - cpu) / 1e7 / std::max(monotonicSeconds() - from, 0.001) * 100;
}

void testWatch() {
    if (GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) < 4)
        return skip(L"the watch over the program's priority",
                    L"on so few processors one busy thread is more than the program's share");
    // From here on this test program stands where Task Warden does: in front of ordinary programs.
    claimResources();
    CHECK(!steppedBack() && GetPriorityClass(GetCurrentProcess()) == HIGH_PRIORITY_CLASS);
    bool back = false, forward = false, atWork = true, called = false;
    DWORD classBack = 0;
    double had = 0, hadReporting = 0;
    std::thread([&] {
        setThreadRole(ThreadRole::Background);
        // At work, and saying so: that is let be. (Only for a while: half a minute would be too long.)
        heartbeat();
        hadReporting = spin(9, true, [] { return steppedBack(); });
        atWork = !steppedBack();
        // In a loop: it does not report any more. What the process does about it takes a few seconds.
        had = spin(20, false, [] { return steppedBack(); });
        back = steppedBack();
        classBack = GetPriorityClass(GetCurrentProcess());
        heartbeat();   // it has come back after all
        forward = !steppedBack();
        // The same once more, and somebody calls the program meanwhile.
        spin(20, false, [] { return steppedBack(); });
        if (steppedBack()) {
            std::thread([] { stayInFront(); }).join();
            called = !steppedBack() && GetPriorityClass(GetCurrentProcess()) == HIGH_PRIORITY_CLASS;
        }
    }).join();
    const std::wstring share = format(L"the thread had %.0f %% and %.0f %% of a processor", hadReporting, had);
    if (!back && had < 95) {
        skip(L"stepping back from a loop", L"this computer is too busy: " + share);
    } else {
        expect(atWork, L"a thread that works hard and reports is let be", share);
        expect(back && classBack == NORMAL_PRIORITY_CLASS, L"a thread in a loop makes the process step back",
               share + format(L", priority class 0x%lX", classBack));
        expect(forward, L"it takes its place again as soon as the thread reports");
        expect(called, L"and when the program is called");
    }
    CHECK(GetPriorityClass(GetCurrentProcess()) ==
          (steppedBack() ? DWORD(NORMAL_PRIORITY_CLASS) : DWORD(HIGH_PRIORITY_CLASS)));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    // (Before anything asks for the folder of the settings: that is remembered.)
    const TempFolder profile(L"resilience");
    hooks::setAppDataRoot(profile.path());
    return runCases(argc, argv, L"resilience_test",
                    {{L"budget", L"what the state of the machine allows", testBudgetLevels},
                     {L"steps", L"from one level to the next", testBudgetSteps},
                     {L"crash-note", L"what the previous copy left behind when it crashed", testCrashNote},
                     {L"watch", L"a thread that does not come back takes the priority away", testWatch}});
}
