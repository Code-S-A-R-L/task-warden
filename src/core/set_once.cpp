#include "core/set_once.h"

#include <windows.h>

#include <cstring>

namespace tw {

void endOnMisuse(const char* rule) noexcept {
    // Straight to the kernel: this may come before anything else works, and has to say what is wrong
    // to whoever runs a test or a build.
    static constexpr char kBefore[] = "Task Warden: a mistake in the program: ", kAfter[] = "\r\n";
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    for (const char* part : {kBefore, rule, kAfter}) {
        OutputDebugStringA(part);
        DWORD written = 0;
        if (out && out != INVALID_HANDLE_VALUE)
            WriteFile(out, part, static_cast<DWORD>(strlen(part)), &written, nullptr);
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   // (no box on the screen that waits for somebody)
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

}   // namespace tw
