// tw trace and bench: live kernel events, and what the program's own sampling costs.
#include "cli/cli.h"

#include "core/etw.h"
#include "core/event_filter.h"

#include <psapi.h>

namespace tw::cli {
namespace {

// The event classes the words of the command line name; without words, the usual ones. False when a
// word names none (which has been said).
bool classesNamed(const std::vector<std::wstring>& words, u32& mask) {
    static const std::pair<const wchar_t*, u32> classes[] = {
        {L"file", EventTracer::CFile},       {L"reg", EventTracer::CRegistry},    {L"registry", EventTracer::CRegistry},
        {L"net", EventTracer::CNetwork},     {L"network", EventTracer::CNetwork}, {L"proc", EventTracer::CProcess},
        {L"process", EventTracer::CProcess}, {L"image", EventTracer::CImage},     {L"disk", EventTracer::CDisk},
        {L"all", EventTracer::CAll}};
    mask = words.empty() ? EventTracer::CProcess | EventTracer::CNetwork | EventTracer::CFile : 0;
    for (const std::wstring& word : words) {
        u32 found = 0;
        for (const auto& [name, bit] : classes)
            if (equalsI(word, name)) found = bit;
        if (!found) {
            err(L"unknown event class '" + word + L"' (file, reg, net, proc, image, disk, all)");
            return false;
        }
        mask |= found;
    }
    return true;
}

// The events that were asked for, printed as they come and counted.
class EventList {
public:
    // `before` (may be null): the processes there were when the trace began.
    EventList(const Args& a, const EventFilter& filter, const EventTracer& tracer, const Snapshot* before)
        : filter_(filter), tracer_(tracer), before_(before), onlyPid_((u32)a.num(L"pid", 0)), quiet_(a.has(L"quiet")),
          limit_((u64)a.num(L"limit", 0)) {
        if (!quiet_) out(bold(table_.header()) + L"\n");
    }

    void add(const std::vector<TraceEvent>& batch) {
        const auto wanted = [&](const TraceEvent& ev) {
            return !onlyPid_ || ev.pid == onlyPid_;
        };
        if (filter_.empty()) {   // (the texts are only looked up for what is printed)
            for (const TraceEvent& ev : batch)
                if (wanted(ev) && count(ev)) print(ev, tracer_.text(ev.path), processOf(ev));
            return;
        }
        EventStore store;   // what the filter works on: events together with their texts
        for (const TraceEvent& ev : batch)
            if (wanted(ev)) store.add(ev, tracer_.text(ev.path), processOf(ev));
        std::vector<u64> matching;
        for (const std::shared_ptr<EventChunk>& chunk : store.chunks())
            filter_.select(*chunk, chunk->first, matching);
        for (const u64 number : matching) {
            const EventStore::Found found = store.find(number);
            if (count(found.event->e)) print(found.event->e, found.path(), found.process());
        }
    }

    void printCounts(u64 delivered, u64 lost) const {
        const std::wstring counted = fmtCount(total_) + L" events counted, " + fmtCount(printed_) + L" printed";
        out(L"\n" +
            bold(counted + L" (" + fmtCount(delivered) + L" delivered by the kernel, " + fmtCount(lost) + L" lost)") +
            L"\n");
        for (int c = 0; c < (int)EvClass::Count; ++c)
            if (counts_[c]) out(format(L"  %-9s ", EventTracer::className((EvClass)c)) + fmtCount(counts_[c]) + L"\n");
    }

private:
    // Counts an event. Is it to be printed as well?
    bool count(const TraceEvent& ev) {
        ++counts_[(int)ev.cls];
        ++total_;
        if (quiet_ || (limit_ && printed_ >= limit_)) return false;
        ++printed_;
        return true;
    }
    std::wstring processOf(const TraceEvent& ev) const {
        std::wstring name = tracer_.processName(ev.pid, ev.time);
        if (name.empty() && before_)
            if (const ProcRow* p = before_->find(ev.pid)) name = p->id->name;
        return name;
    }
    void print(const TraceEvent& ev, std::wstring what, const std::wstring& process) const {
        if (const std::wstring detail = EventTracer::detail(ev); !detail.empty()) what += L"   " + detail;
        out(table_.row({fmtFileTime(ev.time, false, true), process, format(L"%u", ev.pid), EventTracer::opName(ev.op),
                        EventTracer::statusText(ev.status), what}) +
            L"\n");
    }

    const EventFilter& filter_;
    const EventTracer& tracer_;
    const Snapshot* before_;
    const u32 onlyPid_;
    const bool quiet_;
    const u64 limit_;   // print at most this many events (all are still counted); 0: no limit
    const Table table_{std::vector<Column>{{L"TIME", 13},
                                           {L"PROCESS", 22},
                                           {L"PID", 7, true},
                                           {L"OPERATION", 20, false, 1},
                                           {L"RESULT", 18},
                                           {L"PATH / DETAIL"}}};
    u64 counts_[(int)EvClass::Count] = {};
    u64 total_ = 0, printed_ = 0;
};

// How well names could be resolved, and what the trace itself took.
void printTracerFigures(const EventTracer::Stats& ts) {
    out(L"names: " + fmtCount(ts.fileNamesKnown) + L" files and " + fmtCount(ts.keyNamesKnown) +
        L" registry keys known (rundown gave " + fmtCount(ts.rundownFiles) + L" files, " + fmtCount(ts.rundownKeys) +
        L" keys in " + fmtNumber(ts.rundownSeconds, 2) + L" s)\n");
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        out(L"tracer memory: working set " + fmtBytes(pmc.WorkingSetSize) + L" (peak " +
            fmtBytes(pmc.PeakWorkingSetSize) + L")\n");
    auto share = [](const wchar_t* what, u64 part, u64 whole) {
        if (whole)
            out(std::wstring(what) + fmtCount(part) + L" of " + fmtCount(whole) + L" (" +
                fmtPercent(100.0 * (double)part / (double)whole) + L")\n");
    };
    share(L"file events without a path: ", ts.fileUnnamed, ts.fileEvents);
    share(L"registry events on an unknown key: ", ts.registryUnnamed, ts.registryEvents);
}

// Network and disk totals per process while the trace ran, the busiest first. `before` as in EventList.
void printBusiest(std::vector<TracedProcess> processes, const Snapshot* before) {
    constexpr size_t kBusiest = 12;
    auto bytes = [](const TracedProcess& p) {
        return p.io.netSent + p.io.netRecv + p.io.diskRead + p.io.diskWritten;
    };
    std::erase_if(processes, [&](const TracedProcess& p) { return !bytes(p); });
    if (processes.empty()) return;
    std::sort(processes.begin(), processes.end(),
              [&](const TracedProcess& x, const TracedProcess& y) { return bytes(x) > bytes(y); });
    if (processes.size() > kBusiest) processes.resize(kBusiest);
    const Table table({{L"PID", 7, true},
                       {L"PROCESS", 26, false, 1},
                       {L"NET SENT", 12, true},
                       {L"NET RECV", 12, true},
                       {L"DISK READ", 12, true},
                       {L"DISK WRITE", 12, true}});
    out(L"\n" + bold(table.header()) + L"\n");
    for (const TracedProcess& t : processes) {
        // (The sample has the whole name, the kernel's log a shortened one; an id used twice since
        // is told apart by the time.)
        const ProcRow* p = before ? before->find(t.pid) : nullptr;
        const bool sampled = p && (!t.started || sameStart(p->id->createTime, t.started));
        out(table.row({format(L"%u", t.pid), sampled ? p->id->name : t.name, fmtBytes(t.io.netSent),
                       fmtBytes(t.io.netRecv), fmtBytes(t.io.diskRead), fmtBytes(t.io.diskWritten)}) +
            L"\n");
    }
}

}   // namespace

Exit cmdTrace(const Args& a) {
    u32 mask = 0;
    if (!classesNamed(a.pos, mask)) return Exit::Usage;
    const EventFilter filter(a.get(L"filter"));
    if (!filter.problem().empty()) {
        err(L"--filter: " + filter.problem());
        return Exit::Usage;
    }
    if (!isElevated()) {
        err(L"kernel event tracing needs an elevated (administrator) prompt");
        return Exit::Failed;
    }
    const LiveScope live;
    leaveStartFolder();
    EventTracer tracer;
    tracer.setCapture(mask);   // (kept for the start)
    if (std::wstring e; !tracer.start(e)) {
        err(e);
        return Exit::Failed;
    }
    bool complete = true;
    // the trace runs, but not with everything asked for
    if (const std::wstring refused = tracer.lastError(); !refused.empty()) {
        err(refused);
        complete = false;
    }
    const auto before = lookOnce();   // (without it some events have a process number but no name)
    if (!before) complete = false;
    EventList events(a, filter, tracer, before.get());
    const double seconds = (double)a.num(L"seconds", 0), began = monotonicSeconds();
    std::vector<TraceEvent> batch;
    while (!stopping() && tracer.running() && (seconds <= 0 || monotonicSeconds() - began < seconds)) {
        sleepOrStop(200);
        batch.clear();
        tracer.drain(batch);
        events.add(batch);
    }
    if (!tracer.running()) {
        err(L"the trace ended before it was told to: " + tracer.lastError());
        complete = false;
    }
    const std::vector<TracedProcess> processes = tracer.tracedProcesses();
    const EventTracer::Stats figures = tracer.stats();
    const u64 delivered = tracer.eventsSeen(), lost = tracer.eventsLost();
    tracer.stop();   // (nothing below needs it, and it costs the whole machine something)
    events.printCounts(delivered, lost);
    printTracerFigures(figures);
    printBusiest(processes, before.get());
    return complete ? Exit::Ok : Exit::Failed;
}

// Measures what the sampler costs: the figures behind "as light as the original Task Manager".
Exit cmdBench(const Args& a) {
    const LiveScope live;
    const i64 wanted = a.num(a.has(L"samples") ? L"samples" : L"top", 40);
    auto threadCpu = [] {
        FILETIME c{}, e{}, k{}, u{};
        GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u);
        return (double)(fileTimeToU64(k) + fileTimeToU64(u)) / 1e4;   // ms
    };
    const double t0 = monotonicSeconds();
    Sampler sampler;
    sampler.setGpuEnabled(a.has(L"gpu"));
    const double t1 = monotonicSeconds();
    const auto first = sampler.sample();
    const double t2 = monotonicSeconds();
    if (!first->valid) {
        err(L"Windows gave no list of the processes (it may be out of memory): there is nothing to measure");
        return Exit::Failed;
    }
    SampleTiming acc;
    double sum = 0, worst = 0;
    const double cpu0 = threadCpu();
    size_t procs = first->procs.size();
    // the samples taken, and those that came to nothing. Fewer than wanted when it is interrupted
    int n = 0, failed = 0;
    while (n + failed < wanted && sleepOrStop(100)) {
        const double s0 = monotonicSeconds();
        const auto snap = sampler.sample();
        const double d = monotonicSeconds() - s0;
        if (!snap->valid) {
            ++failed;
            continue;
        }
        ++n;
        sum += d;
        worst = std::max(worst, d);
        procs = snap->procs.size();
        acc.query += snap->timing.query;
        acc.system += snap->timing.system;
        acc.windows += snap->timing.windows;
        acc.processes += snap->timing.processes;
        acc.lookups += snap->timing.lookups;
    }
    const double cpu = threadCpu() - cpu0;
    const auto ms = [](double v, int decimals) {
        return fit(fmtNumber(v, decimals), 7, true) + L" ms   ";
    };
    out(L"sampler start    " + ms((t1 - t0) * 1e3, 1) + L"hardware inventory (firmware tables, CPU topology)\n");
    out(L"first sample     " + ms((t2 - t1) * 1e3, 1) +
        format(L"%zu processes opened and identified, services and owners looked up\n", first->procs.size()));
    if (failed)
        err(format(L"%d of the samples came to nothing: the kernel gave no list of the processes, or there was no "
                   L"memory for it",
                   failed));
    const Exit code = failed ? Exit::Failed : Exit::Ok;
    if (!n) return code;
    out(L"steady sample    " + ms(sum / n * 1e3, 2) + format(L"average of %d (worst ", n) + fmtNumber(worst * 1e3, 2) +
        format(L" ms), %zu processes, kernel queries only\n", procs));
    out(L"CPU per sample   " + ms(cpu / n, 2) + L"= " + fmtPercent(cpu / n / 10.0, 2) +
        L" of one core at the default 1 s refresh\n");
    const Table table({{L"WHERE THE TIME GOES (ms)", 28}, {L"FIRST", 10, true}, {L"STEADY", 10, true}});
    out(L"\n" + bold(table.header()) + L"\n");
    auto line = [&](const wchar_t* what, double once, double all) {
        out(table.row({what, fmtNumber(once, 2), fmtNumber(all / n, 2)}) + L"\n");
    };
    line(L"kernel process list", first->timing.query, acc.query);
    line(L"CPU, memory, disk, network", first->timing.system, acc.system);
    line(L"window enumeration", first->timing.windows, acc.windows);
    line(L"per-process work", first->timing.processes, acc.processes);
    line(L"waiting for lookups (capped)", first->timing.lookups, acc.lookups);
    return code;
}

}   // namespace tw::cli
