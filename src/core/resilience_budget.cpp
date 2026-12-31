#include "core/resilience_budget.h"

#include "core/resilience_resources.h"
#include "core/seams.h"

namespace tw {

namespace {

// Where one level ends and the next begins. Commit is what Windows has promised to programs, backed by
// memory and page file: when none is free, allocations fail everywhere, however much physical memory there is.
// (Judgements, not measurements, each with what it stands for.)
constexpr u64 kMB = 1024 * 1024;
// some three times what this program itself has committed in an ordinary run (22 MB): below that,
// its own next allocation may be the one that fails
constexpr u64 kSurvivalCommitFree = 64 * kMB;
constexpr u64 kLeanCommitFree = 512 * kMB;   // room for one large program more, and then there is none
// the same in proportion, for machines with much memory (4 % of 64 GB is 2.5 GB)
constexpr double kLeanCommitFreePct = 4.0;
// nearly full: what we use beyond the essentials is taken from programs that need it
constexpr double kLeanMemoryLoadPct = 95.0;
constexpr double kFullMemoryLoadPct = 80.0;   // extras are only for a machine that is far from full,
constexpr double kFullCommitFreePct = 15.0;   // far from its commit limit,
constexpr double kFullCpuPct = 60.0;          // and has processor time that nobody misses
// about five seconds, at one update a second: a machine that takes a breath between two bursts is
// not better yet
constexpr int kBetterUpdates = 5;
// how often, while memory is short, unused memory of our own is handed back
constexpr u64 kGiveBackEveryMs = 5000;
// half as much again as where Lean ends, so that the reserve is not set aside just to be needed
// again
constexpr u64 kReserveCommitFree = 768 * kMB;

std::atomic<int> g_budget{(int)Budget::Normal};

}   // namespace

constinit std::atomic<int> seam::forcedBudget{-1};

Budget budget() {
    const int forced = seam::forcedBudget.load(std::memory_order_relaxed);
    return (Budget)(forced >= 0 ? forced : g_budget.load(std::memory_order_relaxed));
}

const wchar_t* budgetName(Budget b) {
    switch (b) {
        case Budget::Survival: return L"Survival";
        case Budget::Lean: return L"Lean";
        case Budget::Normal: return L"Normal";
        case Budget::Full: return L"Full";
    }
    return L"";
}

Budget budgetFor(double memoryLoadPct, u64 commitFreeBytes, u64 commitLimitBytes, double cpuPct, bool emergency) {
    const bool commitKnown = commitLimitBytes != 0;
    const double commitFreePct = commitKnown ? 100.0 * (double)commitFreeBytes / (double)commitLimitBytes : 100.0;
    if (emergency || (commitKnown && commitFreeBytes < kSurvivalCommitFree)) return Budget::Survival;
    if (memoryLoadPct >= kLeanMemoryLoadPct || (commitKnown && commitFreeBytes < kLeanCommitFree) ||
        commitFreePct < kLeanCommitFreePct)
        return Budget::Lean;
    if (memoryLoadPct < kFullMemoryLoadPct && commitFreePct > kFullCommitFreePct && cpuPct < kFullCpuPct)
        return Budget::Full;
    return Budget::Normal;
}

Budget BudgetSteps::next(Budget wanted) {
    if (wanted < level) {
        level = wanted;
        betterFor = 0;
    } else if (wanted == level) {
        betterFor = 0;
    } else if (++betterFor >= kBetterUpdates) {
        level = (Budget)((int)level + 1);
        betterFor = 0;
    }
    return level;
}

Budget updateBudget(double memoryLoadPct, u64 commitFreeBytes, u64 commitLimitBytes, double cpuPct) {
    static std::mutex mu;
    static BudgetSteps steps;    // guarded by mu
    static u64 gaveBackAt = 0;   // guarded by mu
    const bool emergency = memoryEmergency();
    bool giveBack = false;
    {
        std::lock_guard lk(mu);
        g_budget.store((int)steps.next(budgetFor(memoryLoadPct, commitFreeBytes, commitLimitBytes, cpuPct, emergency)));
        // Short of memory: what this program holds without using it goes back, now and every few seconds
        // for as long as it lasts.
        const u64 now = GetTickCount64();
        giveBack = steps.level <= Budget::Lean && (!gaveBackAt || now - gaveBackAt >= kGiveBackEveryMs);
        if (giveBack)
            gaveBackAt = now;
        else if (steps.level > Budget::Lean)
            gaveBackAt = 0;
    }
    if (giveBack) giveBackUnusedMemory();
    // Memory is back: set the reserve aside again for the next time.
    if (!emergency && commitFreeBytes > kReserveCommitFree) armMemoryReserve();
    return budget();
}

}   // namespace tw
