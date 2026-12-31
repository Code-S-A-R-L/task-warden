// One answer to "how much can we afford right now", from the state of the machine. The rest of the
// program spends freely when it is high and sheds everything optional when it is low.
#pragma once

#include "core/common.h"

namespace tw {

enum class Budget : int { Survival = 0, Lean = 1, Normal = 2, Full = 3 };
Budget budget();
const wchar_t* budgetName(Budget b);
// Called about once a second with the state of the machine; returns the (possibly new) level. From any thread.
Budget updateBudget(double memoryLoadPct, u64 commitFreeBytes, u64 commitLimitBytes, double cpuPct);

// ---------------------------------------------------------------- how the level is decided
// The two parts of updateBudget(), as functions of nothing but what they are given.

// The level this state of the machine asks for. `memoryLoadPct`: physical memory in use. `commitLimitBytes`:
// what Windows can promise altogether (0: not known, and then neither of the two commit figures counts).
// `emergency`: an allocation of our own has just failed.
Budget budgetFor(double memoryLoadPct, u64 commitFreeBytes, u64 commitLimitBytes, double cpuPct, bool emergency);

// The level from one update to the next: down at once, up one level at a time and only after things have been
// better for several updates in a row, so that it does not flap at a threshold.
struct BudgetSteps {
    Budget level = Budget::Normal;
    int betterFor = 0;   // updates in a row that asked for a higher level
    Budget next(Budget wanted);
};

}   // namespace tw
