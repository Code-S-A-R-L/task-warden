// From the events in a trace file to one record for each start and end of a process: the part of
// core/tracefile.cpp that works on what it is given and asks Windows for nothing (but what the
// layout of an event is, and for that a test can put in an answer of its own). The events come out of
// a file that anybody with administrator rights can have written.
#pragma once

#include "core/tracefile.h"

#include <evntcons.h>

namespace tw::tracefile {

// What is read from the events of the Kernel-Process provider.
enum class Field : u8 {
    ProcessId,
    ParentId,
    SessionId,
    ExitCode,
    CreateTime,
    ExitTime,
    ImageName,
    Count,
    Other = Count
};
Field fieldNamed(std::wstring_view name);   // by the name the provider's manifest gives it

// One value in such an event: its type (TDH_INTYPE_...) and which it is.
struct LayoutItem {
    u16 inType = 0;
    Field field = Field::Other;
};
// Tells the values an event consists of, in order, up to the first one whose size cannot be told from
// its type. False: that is not known (now).
using LayoutLookup = std::function<bool(EVENT_RECORD& event, std::vector<LayoutItem>& items)>;
// The same from the provider's manifest, as Windows has it. Needs tdh.dll.
bool layoutFromManifest(EVENT_RECORD& event, std::vector<LayoutItem>& items);

class LifeReader {
public:
    explicit LifeReader(LayoutLookup lookUp = layoutFromManifest) : lookUp_(std::move(lookUp)) {}

    // The next event of the trace. Those that are not about processes are passed over.
    void onEvent(EVENT_RECORD& event);
    void lost() { ++notDecoded_; }   // an event that could not be taken in at all

    // The end of the trace. `code`: a Win32 error, when it could not be read to its end (what came
    // before that counts all the same). `incomplete`: what is known to be missing already. Hands out
    // the records in the order things happened.
    TraceReading finish(u32 code, std::wstring incomplete, std::vector<ProcLife>& out);

private:
    // The two kinds of event a process start or end is reported by (see core/tracefile.h).
    enum ReportedBy : u8 { ByKernel = 1, ByProvider = 2 };
    struct Noted {
        size_t at = 0;   // in lives_
        u8 by = 0;       // ReportedBy: the kinds of event that have reported it
    };
    // One kind of event. Its layout is worked out once: it has grown over the versions of Windows.
    struct Kind {
        GUID provider{};
        u16 id = 0;
        u8 version = 0;
        bool known = false;
        u8 failures = 0;   // of looking it up. Not final: memory may have been short, or the manifest's file busy
        std::vector<LayoutItem> items;
    };
    struct Values;

    const Kind* layoutOf(EVENT_RECORD& event);
    bool valuesOf(EVENT_RECORD& event, Values& values);
    void onKernelEvent(const EVENT_RECORD& event);
    void onProviderEvent(EVENT_RECORD& event);
    bool endedSince(u32 pid, size_t start) const;
    Noted* sameStartAs(const ProcLife& life, ReportedBy by);
    void start(ProcLife&& life, ReportedBy by, bool exactTime);
    void end(ProcLife&& life, ReportedBy by);

    LayoutLookup lookUp_;
    std::vector<ProcLife> lives_;
    std::unordered_map<u32, Noted> lastStart_, lastEnd_;   // process id -> its latest start / end
    std::vector<Kind> kinds_;                              // a handful
    u64 notDecoded_ = 0;                                   // events about processes that are missing from lives_
};

// Was the file cut short? Windows writes a trace a whole buffer at a time, so anything else at the end
// is what is left of one. `bufferBytes`: from the file's own header.
constexpr bool breaksOff(u64 fileBytes, u32 bufferBytes) {
    return bufferBytes && fileBytes % bufferBytes != 0;
}

}   // namespace tw::tracefile
