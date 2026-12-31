#include "core/nt.h"

namespace tw::nt {

const wchar_t* threadStateName(ULONG state) {
    static const wchar_t* names[] = {
        L"Initialized", L"Ready",      L"Running",        L"Standby",   L"Terminated",
        L"Waiting",     L"Transition", L"Deferred ready", L"Gate wait", L"Waiting for swap-in"};
    return state < _countof(names) ? names[state] : L"Unknown";
}

const wchar_t* waitReasonName(ULONG reason) {
    static const wchar_t* names[] = {L"Executive",        L"Free page",
                                     L"Page in",          L"Pool allocation",
                                     L"Delay execution",  L"Suspended",
                                     L"User request",     L"Executive",
                                     L"Free page",        L"Page in",
                                     L"Pool allocation",  L"Delay execution",
                                     L"Suspended",        L"User request",
                                     L"Event pair",       L"Queue",
                                     L"LPC receive",      L"LPC reply",
                                     L"Virtual memory",   L"Page out",
                                     L"Rendezvous",       L"Keyed event",
                                     L"Terminated",       L"Process in swap",
                                     L"CPU rate control", L"Callout stack",
                                     L"Kernel",           L"Resource",
                                     L"Push lock",        L"Mutex",
                                     L"Quantum end",      L"Dispatch interrupt",
                                     L"Preempted",        L"Yield execution",
                                     L"Fast mutex",       L"Guarded mutex",
                                     L"Rundown",          L"Alert by thread ID",
                                     L"Deferred preempt", L"Physical fault",
                                     L"I/O ring",         L"MDL cache"};
    return reason < _countof(names) ? names[reason] : L"Unknown";
}

namespace {
constexpr size_t kFirstBytes = 0x10000;    // where a caller without a buffer starts
constexpr size_t kSlackBytes = 0x4000;     // the list grows while we ask for it again
constexpr size_t kMaxBytes = 0x40000000;   // 1 GB, about 26 million handles: nothing sensible is larger
constexpr size_t kKeepBytes = 0x400000;    // buffers up to this size are never given back
constexpr int kAttempts = 12;              // each at least a quarter larger than the one before
}   // namespace

NTSTATUS querySystemInfo(SysInfoClass cls, std::vector<u8>& buf, size_t* valid) {
    if (valid) *valid = 0;
    // A passing rush of processes or handles must not hold on to its memory for good. It is given
    // back here, before the query: afterwards the list points into the buffer, which must not move.
    if (buf.capacity() > kKeepBytes && buf.size() < buf.capacity() / 4) {
        try {
            buf.shrink_to_fit();
        } catch (const std::bad_alloc&) {
            // No room for the smaller copy: go on with the large one.
        }
    }
    if (buf.size() < kFirstBytes) buf.resize(kFirstBytes);
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        const size_t size = std::min(buf.size(), kMaxBytes);   // (fits the ULONG the kernel takes)
        ULONG need = 0;
        const NTSTATUS st = NtQuerySystemInformation(cls, buf.data(), (ULONG)size, &need);
        if (!bufferTooSmall(st)) {
            // A success without a length would be a surprise; the whole buffer is the only bound left then.
            const size_t got = need && need <= size ? need : size;
            if (ok(st) && valid) *valid = got;
            // (never moves the data)
            if (ok(st) && buf.size() > kKeepBytes && got < buf.size() / 8) buf.resize(got * 2);
            return st;
        }
        if (size >= kMaxBytes) break;
        const size_t larger = std::min(std::max<size_t>(need, size) + size / 4 + kSlackBytes, kMaxBytes);
        buf.clear();   // nothing in it is worth copying to the larger one
        buf.resize(larger);
    }
    return kStatusInfoLengthMismatch;
}

}   // namespace tw::nt
