#include "hooks/test_only.h"

#include "hooks/core_faults.h"

#include "core/resilience_budget.h"
#include "core/seams.h"

namespace tw::hooks {

namespace {

struct Blocked {
    std::mutex mu;
    std::vector<std::wstring> names;   // in lower case
};
Blocked& blocked() {
    static Blocked& b = *new Blocked;   // never destroyed: threads may ask to the very end
    return b;
}

HMODULE inPlaceOf(const wchar_t* dll, bool foundation) noexcept {
    Blocked& b = blocked();
    const std::lock_guard lk(b.mu);
    for (const std::wstring& name : b.names)
        if (name == dll || (name == L"*" && !foundation)) return GetModuleHandleW(L"ntdll.dll");
    return nullptr;
}

}   // namespace

void blockDll(const std::wstring& name) {
    std::wstring lower = toLower(name);
    if (lower != L"*" && !endsWithI(lower, L".dll")) lower += L".dll";
    {
        Blocked& b = blocked();
        const std::lock_guard lk(b.mu);
        b.names.push_back(std::move(lower));
    }
    seam::dllStandIn.store(inPlaceOf, std::memory_order_release);
    seam::forgetDllAnswers();
}

void forceBudget(int level) {
    seam::forcedBudget.store(level < 0 ? -1 : std::clamp(level, (int)Budget::Survival, (int)Budget::Full));
}

}   // namespace tw::hooks
