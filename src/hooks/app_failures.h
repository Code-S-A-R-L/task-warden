// Ways for the windowed program to fail on purpose.
#pragma once

#include "core/common.h"

namespace app::hooks {

// Uses up this process's quota of GDI or USER handles, for real, when `spec` ("gdi" or "user") says
// so. `early`: this is the moment before there is a window (a spec ending in ":early" means that one).
void exhaustHandles(const std::wstring& spec, bool early);

enum class Crash { AccessViolation, StackOverflow, Exception, FailFast, CorruptedHeap };
struct CrashOrder {
    Crash how = Crash::AccessViolation;
    int afterMs = 0;
    bool onOwnThread = false;   // on a thread in the background, and not on the window's
};
// "how[:milliseconds]", where how is ui, thread, stack, throw, fastfail or heap. Nothing: none of these.
std::optional<CrashOrder> crashFromText(const std::wstring& spec);
// The failure itself, on the thread that calls this.
[[noreturn]] void crashNow(Crash how);
void crashInBackground(int afterMs);   // an access violation

}   // namespace app::hooks
