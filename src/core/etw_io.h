// What a kernel trace adds up for a process, as the sampler takes it over from the trace
// (Sampler::setTraceIoSource, EventTracer::processIo), and how the two agree on which process that is.
// Apart from core/etw.h and core/process.h, so that neither needs the other for it.
#pragma once

#include "core/common_types.h"

namespace tw {

// The time a kernel event about a new process carries and the creation time the process itself
// reports are two readings of the clock. Two starts of one process id this close together are the
// same start - for everybody who puts the two side by side.
constexpr u64 kSameStart = 2 * 10'000'000ull;   // two seconds, in FILETIME units
constexpr bool sameStart(u64 a, u64 b) {
    return (a > b ? a - b : b - a) < kSameStart;
}

// Bytes since the trace began, or since the process did.
struct TraceIo {
    u64 netSent = 0, netRecv = 0, diskRead = 0, diskWritten = 0;
    u64 started = 0;   // when the process they belong to was created (see sameStart); 0: not known
};

}   // namespace tw
