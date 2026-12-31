#include "hooks/test_only.h"

#include "hooks/app_failures.h"

#include <stdexcept>

#include "core/resilience.h"

namespace app::hooks {

using namespace tw;

namespace {

#pragma warning(push)
#pragma warning(disable : 4717)   // "recursive on all control paths": that is the point
__declspec(noinline) int recurseForever(volatile int* sink, int depth) {
    volatile char pad[4096];
    pad[0] = (char)depth;
    *sink += pad[0];
    return recurseForever(sink, depth + 1) + pad[0];
}
#pragma warning(pop)

[[noreturn]] void readNothing() {
    for (;;)
        *reinterpret_cast<volatile int*>(nullptr) = 1;
}

}   // namespace

void exhaustHandles(const std::wstring& spec, bool early) {
    if (early != endsWithI(spec, L":early")) return;
    constexpr int kMoreThanTheQuota = 20000;
    if (startsWithI(spec, L"gdi")) {
        for (int i = 0; i < kMoreThanTheQuota; ++i)
            if (!CreatePen(PS_SOLID, 1, RGB(i & 255, 0, 0))) break;
    } else if (startsWithI(spec, L"user")) {
        for (int i = 0; i < kMoreThanTheQuota; ++i)
            if (!CreateMenu()) break;
    }
}

std::optional<CrashOrder> crashFromText(const std::wstring& spec) {
    static const std::pair<const wchar_t*, Crash> kWays[] = {
        {L"ui", Crash::AccessViolation}, {L"thread", Crash::AccessViolation}, {L"stack", Crash::StackOverflow},
        {L"throw", Crash::Exception},    {L"fastfail", Crash::FailFast},      {L"heap", Crash::CorruptedHeap}};
    constexpr int kUsually = 1500;
    const size_t colon = spec.find(L':');
    const std::wstring name = spec.substr(0, colon);
    for (const auto& [word, how] : kWays) {
        if (!equalsI(name, word)) continue;
        CrashOrder order;
        order.how = how;
        order.afterMs = colon == std::wstring::npos ? kUsually : std::max(0, _wtoi(spec.c_str() + colon + 1));
        order.onOwnThread = equalsI(name, L"thread");
        return order;
    }
    return std::nullopt;
}

void crashInBackground(int afterMs) {
    (void)startDetached([afterMs] {
        Sleep((DWORD)afterMs);
        readNothing();
    });
}

void crashNow(Crash how) {
    switch (how) {
        case Crash::AccessViolation: break;
        case Crash::StackOverflow: {
            volatile int sink = 0;
            recurseForever(&sink, 0);
            break;
        }
        case Crash::Exception: throw std::runtime_error("debug crash");
        case Crash::FailFast:
            // What a failed stack or control-flow check does: the process ends at once, and no
            // handler inside it runs.
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        case Crash::CorruptedHeap: {
            // A heap that is found corrupted: written past the end of a block, which is then freed
            // (twice, should once not be enough for the heap to notice).
            const HANDLE heap = GetProcessHeap();
            volatile char* block = static_cast<char*>(HeapAlloc(heap, 0, 32));
            for (int i = 0; block && i < 64; ++i)
                block[32 + i] = 0x41;
            HeapFree(heap, 0, const_cast<char*>(block));
            HeapFree(heap, 0, const_cast<char*>(block));
            __fastfail(FAST_FAIL_HEAP_METADATA_CORRUPTION);   // (the heap let it pass: end the same way it would have)
        }
    }
    readNothing();
}

}   // namespace app::hooks
