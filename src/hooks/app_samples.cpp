#include "hooks/test_only.h"

#include "hooks/app_samples.h"

namespace app::hooks {

using namespace tw;

std::vector<TraceEvent> sampleEvents(const Snapshot& snap) {
    struct Sample {
        EvOp op;
        EvClass cls;
        u32 status;
        u64 a, b;
    };
    constexpr u32 kNotFound = 0xC0000034, kAccessDenied = 0xC0000022;
    static constexpr Sample kSamples[] = {{EvOp::FileCreate, EvClass::File, 0, 0x01000060, 0x300000080ull},
                                          {EvOp::FileRead, EvClass::File, 0, 4096, 65536},
                                          {EvOp::RegOpenKey, EvClass::Registry, kNotFound, 0, 0},
                                          {EvOp::RegQueryValue, EvClass::Registry, 0, 0, 0},
                                          {EvOp::TcpSend, EvClass::Network, 0, 1460, 0},
                                          {EvOp::FileCreate, EvClass::File, kAccessDenied, 0x01000060, 0x100000000ull},
                                          {EvOp::ProcessStart, EvClass::Process, 0, 4, 0},
                                          {EvOp::ImageLoad, EvClass::Image, 0, 0x7FFA00000000ull, 2097152}};
    constexpr u32 kRows = 60;
    constexpr u64 kApart = 1'300'000;   // FILETIME units: 0.13 s from one to the next
    const u64 now = nowFileTime();
    const u32 pid = snap.procs.empty() ? kPidSystem : snap.procs[std::min<size_t>(20, snap.procs.size() - 1)].pid();
    std::vector<TraceEvent> events;
    events.reserve(kRows);
    for (u32 i = 0; i < kRows; ++i) {
        const Sample& d = kSamples[i % std::size(kSamples)];
        TraceEvent e;
        e.time = now - (kRows - i) * kApart;
        e.pid = pid;
        e.tid = 1000 + i;
        e.op = d.op;
        e.cls = d.cls;
        e.status = d.status;
        e.a = d.a;
        e.b = d.b;
        e.durationUs = 40 + i * 7;
        events.push_back(e);
    }
    return events;
}

}   // namespace app::hooks
