// tw history, ancestry and mothers: the process history. The files are the ones the window keeps
// while it runs (see historyDir in core/history_store.h); --dir points somewhere else.
//
// One copy at a time writes to a history folder. Reading goes on beside it, so most commands do not
// care whether the window is running. The two that change files, `history clear` and `history boot
// import`, do nothing then and say so: the window has the records in memory as well and would write
// them again, and it reads what was recorded from boot itself.
#include "core/history.h"

#include "cli/cli.h"
#include "core/bootcapture.h"
#include "core/etw.h"

namespace tw::cli {
namespace {

constexpr u32 kMostRecords = 500000;   // what a listing reads at the most: the newest

// The folder to work in. False when there is none (which has been said).
bool historyFolder(const Args& a, std::wstring& dir) {
    if (a.has(L"dir")) {
        dir = a.get(L"dir");
        return true;
    }
    dir = historyDir();
    if (!dir.empty()) return true;
    err(L"there is no folder for the history: nothing says where this user's files are kept, or that place cannot be "
        L"used; name a folder with --dir");
    return false;
}

// The moment --since names (0: no limit).
u64 sinceTime(const Args& a) {
    double seconds = 0;
    if (!a.has(L"since") || !parseSpan(a.get(L"since"), seconds)) return 0;
    const u64 now = nowFileTime();
    const double ticks = seconds * 1e7;
    return ticks < (double)now ? now - (u64)ticks : 0;   // (further back than the calendar goes: everything)
}

// A copy with administrator rights keeps its history apart from the user's (see historyDir), so what
// somebody looks for can be in the other one. Empty for a folder named with --dir.
std::wstring otherHistory(const Args& a) {
    if (a.has(L"dir") || !thisMachine().historiesApart()) return {};
    return isElevated() ? L"Task Warden without administrator rights keeps a history of its own; an ordinary prompt "
                          L"shows that one."
                        : L"Task Warden running as administrator keeps a history of its own; an administrator prompt "
                          L"shows that one.";
}

// The end of a command that has printed what there is. `problem`: why that is not all of it, if so.
Exit readOutcome(const std::wstring& problem) {
    if (problem.empty()) return Exit::Ok;
    err(L"this is not the whole history: " + problem);
    return Exit::Failed;
}

struct Chosen {
    std::vector<ProcRecord> records;
    size_t recorded = 0;    // how many there are in all
    std::wstring problem;   // why not all could be read; or empty
};
// The records that are asked for, out of what the files in `dir` hold. The words from `firstWord`
// on are the filter.
Chosen chooseRecords(const Args& a, const std::wstring& dir, size_t firstWord) {
    Chosen chosen;
    std::vector<ProcRecord> all;
    chosen.problem = historyLoad(dir, all, kMostRecords).problem;
    chosen.recorded = all.size();
    std::wstring words;
    for (size_t i = firstWord; i < a.pos.size(); ++i)
        words += (words.empty() ? L"" : L" ") + a.pos[i];
    const HistoryFilter filter(words);
    const u64 since = sinceTime(a);
    for (ProcRecord& r : all)
        if (r.start >= since && filter.matches(r)) chosen.records.push_back(std::move(r));
    const size_t last = (size_t)a.num(a.has(L"last") ? L"last" : L"top", 0);
    if (last && chosen.records.size() > last)
        chosen.records.erase(chosen.records.begin(), chosen.records.end() - (ptrdiff_t)last);
    return chosen;
}

std::wstring endText(const ProcRecord& r, u64 now) {
    if (!r.isEnded()) return L"running";
    const std::optional<double> lived = r.lifetime(now);
    if (!lived) return L"ended, unseen";
    return (r.isEndApprox() ? L"~" : L"") + historyDuration(*lived);
}

const Table& historyTable() {
    static const Table table({{L"STARTED", 20},
                              {L"PID", 7, true},
                              {L"PROCESS", 24, false, 2},
                              {L"LIVED", 14},
                              {L"EXIT", 11},
                              {L"STARTED BY", 34},
                              {L"COMMAND LINE"}});
    return table;
}

// `before`: how many cells stand in front of it on its line.
std::wstring historyRow(const ProcRecord& r, u64 now, int before = 0) {
    std::wstring exitCode;
    if (r.hasExitCode) exitCode = r.exitCode > 0xFFFF ? fmtHex(r.exitCode, 8) : std::to_wstring(r.exitCode);
    const std::wstring commandLine =
        clipped(r.commandLine.empty() ? r.path : r.commandLine, lineLimit() - before - historyTable().fixedWidth());
    return historyTable().row({historyTime(r.start, true), std::to_wstring(r.pid), r.name, endText(r, now), exitCode,
                               originLabel(r.origin), commandLine}) +
           L"\n";
}

// The files plus what is running now, for the commands that look at the present. False when Windows
// does not say what is running (which has been said). `problem`: why that is not all of it, if so.
bool loadHistoryWithNow(const std::wstring& dir, ProcessHistory& history, std::wstring& problem) {
    const auto snap = lookOnce(kOwnersMs);
    if (!snap) return false;
    ProcessHistory::Config config;
    config.dir = dir;
    config.readOnly = true;
    config.keepOnDisk = false;
    config.checkFiles = false;
    history.start(config, nullptr);
    history.onSnapshot(*snap);
    const bool settled = history.flush();
    problem = history.status().problem;
    if (problem.empty() && !settled)
        problem = L"it took too long to find out what started the processes that are running now";
    return true;
}

// What `history watch` prints: each start and each end once, out of a history that began with it.
class News {
public:
    explicit News(u64 beganAt) : beganAt_(beganAt) {}
    u64 starts() const { return starts_; }
    // Prints what has become known since the last time. A start is held back until it is known what
    // started it (that takes a moment) - unless this is the `last` time.
    void print(const ProcessHistory& history, bool last) {
        const u64 current = history.revision();
        if (!waiting_ && current == revision_) return;
        revision_ = current;
        waiting_ = false;
        const u64 now = nowFileTime();
        std::unordered_map<u64, Printed> still;
        // (the records themselves are not copied)
        const std::vector<ProcessHistory::Shared> records = history.snapshotRecords();
        for (const ProcessHistory::Shared& record : records) {
            const ProcRecord& r = *record;
            Printed p;
            if (auto it = printed_.find(r.id); it != printed_.end()) p = it->second;
            if (r.start < beganAt_) p.start = true;   // what was running already is not news
            if (!p.start &&
                (last || !r.origin.detail.empty() || r.isEnded() || r.lifetime(now).value_or(0) > kPatience)) {
                p.start = true;
                printStart(r, now);
            }
            if (r.isEnded() && p.start && !p.end) {
                p.end = true;
                if (r.end >= beganAt_) printEnd(r, now);
            }
            if (!p.start) waiting_ = true;
            still.emplace(r.id, p);
        }
        printed_.swap(still);
    }

private:
    static constexpr double kPatience = 2.0;   // seconds a process has run by when its start is printed in any case
    struct Printed {
        bool start = false, end = false;
    };

    void printStart(const ProcRecord& r, u64 now) {
        ++starts_;
        out(L"+ " + historyRow(r, now, 2));
        if (!r.creatorPid) return;
        const std::wstring creator = (r.creatorName.empty() ? L"process" : r.creatorName) +
                                     format(L" (%u), not by its recorded parent (%u)", r.creatorPid, r.ppid);
        out(dim(L"    created by " + safe(creator)) + L"\n");
    }
    static void printEnd(const ProcRecord& r, u64 now) {
        std::wstring line = format(L"- %-20s%7u  ", historyTime(r.end, true).c_str(), r.pid) + fit(r.name, 24) +
                            L"ended after " + endText(r, now);
        if (r.hasExitCode) line += format(L", exit code %u", r.exitCode);
        out(dim(line) + L"\n");
    }

    u64 beganAt_;
    std::unordered_map<u64, Printed> printed_;   // for the records the history still holds, and no others
    u64 revision_ = 0, starts_ = 0;
    bool waiting_ = true;   // nothing has been looked at yet, or a start is still to be printed
};

Exit switchBootCapture(bool on) {
    std::vector<std::wstring> log;
    const std::wstring e = setBootCaptureFromHere(on, log);
    for (const std::wstring& line : log)
        out(safe(line) + L"\n");
    if (e.empty()) return Exit::Ok;
    err(e);
    return Exit::Failed;
}

}   // namespace

Exit cmdHistory(const Args& a) {
    std::wstring dir;
    if (!historyFolder(a, dir)) return Exit::Failed;
    const Chosen chosen = chooseRecords(a, dir, 0);
    const std::vector<ProcRecord>& records = chosen.records;
    if (a.has(L"json")) {
        out(L"[\n");
        for (size_t i = 0; i < records.size() && !stopping(); ++i)
            out(L"  " + historyJson(records[i]) + (i + 1 < records.size() ? L",\n" : L"\n"));
        out(L"]\n");
    } else if (a.has(L"csv")) {
        out(historyCsvHeader());
        for (size_t i = 0; i < records.size() && !stopping(); ++i)
            out(historyCsvLine(records[i]));
    } else if (chosen.recorded) {
        out(bold(historyTable().header()) + L"\n");
        const u64 now = nowFileTime();
        for (size_t i = 0; i < records.size() && !stopping(); ++i)
            out(historyRow(records[i], now));
        out(dim(format(L"%zu of %zu recorded processes. ~ before a lifetime: approximate.", records.size(),
                       chosen.recorded)) +
            L"\n");
        const std::wstring other = otherHistory(a);
        out(dim(L"Kept in " + safe(dir) + (other.empty() ? L"" : L". ") + other) + L"\n");
    } else if (chosen.problem.empty()) {
        out(L"No process history is kept in " + safe(dir) +
            L" yet.\nTask Warden writes it while it runs; `tw history watch` records here and now.\n");
        if (const std::wstring other = otherHistory(a); !other.empty()) out(other + L"\n");
    }
    return readOutcome(chosen.problem);
}

Exit cmdHistoryExport(const Args& a) {
    std::wstring dir;
    if (!historyFolder(a, dir)) return Exit::Failed;
    const std::wstring& file = a.pos[0];
    const Chosen chosen = chooseRecords(a, dir, 1);
    const bool json = a.has(L"json") || (!a.has(L"csv") && endsWithI(file, L".json"));
    if (const std::wstring e = historyExport(file, json, chosen.records); !e.empty()) {
        err(e);
        return Exit::Failed;
    }
    out(format(L"%zu processes written to ", chosen.records.size()) + safe(file) + L"\n");
    return readOutcome(chosen.problem);
}

// Live: records process starts and ends here and now, and prints them as they happen.
Exit cmdHistoryWatch(const Args& a) {
    const LiveScope live;
    const u64 beganAt = nowFileTime();
    EventTracer tracer;
    ProcessHistory history;
    const ScopeExit stopBoth{[&] {   // the two refer to each other: both are stopped before either goes
        tracer.stop();
        history.stop();
    }};
    leaveStartFolder();
    ProcessHistory::Config config;   // (without a folder: it does not matter who keeps the history on disk)
    config.keepOnDisk = false;
    config.checkFiles = false;
    config.maxRecords = 4096;   // the oldest that have ended are let go beyond that: they have been printed
    history.start(config, tracer);
    const bool administrator = isElevated();
    std::wstring why;
    bool exact = administrator && tracer.start(why);
    if (exact) {
        out(dim(L"Every process start is reported by the kernel. Ctrl+C to stop.") + L"\n");
    } else {
        if (administrator) err(why);
        out(dim(std::wstring(administrator ? L"" : L"Not running as administrator. ") +
                L"Sampling once a second: short-lived processes can be missed. Ctrl+C to stop.") +
            L"\n");
    }
    out(bold(historyTable().header()) + L"\n");
    Sampler sampler;
    sampler.setGpuEnabled(false);
    News news(beganAt);
    const double seconds = (double)a.num(L"seconds", 0), began = monotonicSeconds();
    while (!stopping() && (seconds <= 0 || monotonicSeconds() - began < seconds)) {
        history.onSnapshot(*sampler.sample());   // (one without a list of processes is passed over there)
        sleepOrStop(1000);
        if (exact && !tracer.running()) {
            exact = false;
            err(L"the kernel trace has ended (" + tracer.lastError() +
                L"): from here on processes are found by looking once a second");
        }
        news.print(history, false);
    }
    news.print(history, true);
    out(dim(format(L"%llu process starts seen in %.0f s.", news.starts(), monotonicSeconds() - began)) + L"\n");
    if (exact && !history.exactCapture())
        err(L"some may be missing: the kernel reported more in a short time than could be taken in");
    return Exit::Ok;
}

Exit cmdHistoryClear(const Args& a) {
    std::wstring dir;
    if (!historyFolder(a, dir)) return Exit::Failed;
    if (!a.has(L"yes")) {
        err(L"this deletes the process history kept in " + dir + L"; add --yes to do it");
        return Exit::Usage;
    }
    // Refused while a window (or tray) copy keeps its history there: it has it in memory as well, and
    // would go on writing it. The message says where to clear it then.
    if (const std::wstring e = historyDelete(dir); !e.empty()) {
        err(L"the process history in " + dir + L" is not deleted: " + e);
        return Exit::Failed;
    }
    out(L"The process history in " + safe(dir) + L" is deleted.\n");
    if (const std::wstring other = otherHistory(a); !other.empty()) out(dim(other) + L"\n");
    return Exit::Ok;
}

// The capture from boot (core/bootcapture.h).
Exit cmdBootOn(const Args&) {
    return switchBootCapture(true);
}
Exit cmdBootOff(const Args&) {
    return switchBootCapture(false);
}

Exit cmdBootImport(const Args& a) {
    if (!bootCaptureRefusal().empty()) {
        err(L"reading what Windows recorded from boot needs administrator rights");
        return Exit::Failed;
    }
    ProcessHistory::Config config;
    if (!historyFolder(a, config.dir)) return Exit::Failed;
    config.checkFiles = false;
    // How long records are kept is a setting of the window, which clears up by it: nothing goes for its
    // age here. The usual limit for all files together holds, and the oldest go to make room.
    // A folder named with --dir is somebody's own collection: nothing is ever deleted from that.
    config.keepDays = 0;
    config.sweep = !a.has(L"dir");
    if (!config.sweep) config.maxDiskMb = 0;
    const auto snap = lookOnce(kOwnersMs);   // what is running now, so that it is not taken for ended
    if (!snap) return Exit::Failed;
    const LiveScope whole;   // each recording is stopped, set aside and started again: not to be cut short in between
    ProcessHistory history;
    history.start(config, nullptr);
    // A history that cannot be written would not take what was recorded. That is known now, before the
    // sessions are touched.
    if (const ProcessHistory::Status status = history.status(); !status.saving) {
        if (status.otherWriter)
            err(L"nothing was read: Task Warden is running and keeps the history in " + config.dir +
                L". Use its History page, or close it first.");
        else
            err(L"nothing was read, because it could not be kept: " +
                (status.problem.empty() ? L"the history in " + config.dir + L" cannot be written" : status.problem));
        return Exit::Failed;
    }
    history.onSnapshot(*snap);
    size_t added = 0;
    const std::wstring e = importBootCapture(history, added);
    history.stop();   // (writes what is waiting)
    if (e.empty() || added) out(format(L"%zu processes added to the history from the boot-time trace.\n", added));
    if (e.empty()) return Exit::Ok;
    err(e);
    return Exit::Failed;
}

// What the capture records on this machine, without switching it on: sessions made the same way run
// for a few seconds and are read back.
Exit cmdBootTrial(const Args& a) {
    const LiveScope live;   // the sessions belong to the whole machine and outlive a process that is cut short
    std::vector<ProcLife> lives;
    const std::wstring e = bootCaptureTrial((u32)a.num(L"seconds", 5), lives, stopping);
    for (const ProcLife& l : lives) {   // (when something went wrong: what could be read all the same)
        const wchar_t* kind = l.what == ProcLife::What::Start ? L"start"
                              : l.what == ProcLife::What::End ? L"end"
                                                              : L"running";
        out(format(L"%s\t%s\t%u\t%u\t%u\t%u\t", kind, historyTime(l.time, false).c_str(), l.pid, l.ppid, l.creatorPid,
                   l.exitCode) +
            safe(l.imageName) + L"\t" + safe(l.imagePath) + L"\t" + safe(l.userSid) + L"\t" + safe(l.commandLine) +
            L"\n");
    }
    if (e.empty()) return Exit::Ok;
    err(e);
    return Exit::Failed;
}

Exit cmdBootStatus(const Args&) {
    const BootCaptureState st = bootCaptureState();
    out(std::wstring(L"Capture from boot is ") + (st.on ? L"on" : L"off") +
        (st.on ? (st.commandLines ? L", with command lines" : L", without command lines") : L"") + L".\n");
    if (!bootCaptureRefusal().empty())
        out(dim(L"(Without administrator rights the sessions and their files cannot be looked at.)") + L"\n");
    for (const BootCaptureState::Session& s : st.sessions) {
        if (!s.registered && !s.incomplete && !s.fileBytes) continue;
        std::wstring line = L"  " + s.name + L": ";
        line += s.registered   ? L"registered"
                : s.incomplete ? L"registered only in part (turning the capture on or off puts that right)"
                               : L"not registered";
        if (s.running) line += L", recording";
        if (s.statusKnown && s.lastStartError)
            line += L", failed to start when Windows last started: " + errorMessage(s.lastStartError);
        if (s.statusKnown && !s.lastStartError) line += L", started fine when Windows last started";
        if (s.fileBytes) line += L", " + fmtBytes(s.fileBytes) + L" in " + s.file;
        out(safe(line) + L"\n");
    }
    if (!st.on)
        out(format(L"Turning it on (tw history boot on, or Settings in the window) needs administrator rights and "
                   L"takes at most %u MB of disk.\n",
                   bootCaptureMaxMb()));
    return Exit::Ok;
}

Exit cmdAncestry(const Args& a) {
    std::wstring dir;
    if (!historyFolder(a, dir)) return Exit::Failed;
    ProcessHistory history;
    std::wstring problem;
    if (!loadHistoryWithNow(dir, history, problem)) return Exit::Failed;
    // The record that matches, by process id or else by name (the rule of resolveTargets, which knows
    // running processes only): one that runs before one that has ended, and of those the one that
    // started last.
    ProcessHistory::Shared target;
    const std::wstring who = trim(a.pos[0]);
    const std::optional<u32> pid = pidTyped(who);
    for (const ProcessHistory::Shared& r : history.snapshotRecords()) {
        if (pid ? r->pid != *pid : !nameTyped(r->name, who)) continue;
        const bool sameState = target && r->isEnded() == target->isEnded();
        if (!target || (sameState ? r->start >= target->start : !r->isEnded())) target = r;
    }
    if (!target) {
        err(L"no process '" + a.pos[0] + L"' is running or in the history");
        if (const std::wstring other = otherHistory(a); !other.empty()) errLine(other);
        return Exit::Failed;
    }
    const std::vector<AncestryStep> chain = history.ancestry(target->id);
    if (a.has(L"json")) {
        std::vector<std::wstring> items;
        for (const AncestryStep& s : chain)
            items.push_back(s.recorded ? historyJson(s.rec)
                                       : JsonObject().number(L"pid", s.rec.pid).flag(L"recorded", false).done());
        out(jsonLines(items));
        return readOutcome(problem);
    }
    int indent = 0;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it, indent += 2) {
        const ProcRecord& r = it->rec;
        const std::wstring pad((size_t)indent, L' ');
        if (!it->recorded) {
            out(pad +
                dim(format(L"process %u: nothing is recorded about it (it had exited before this history began)",
                           r.pid)) +
                L"\n");
            continue;
        }
        std::wstring state = !r.isEnded()     ? L"running"
                             : r.endNotSeen() ? L"exited (not seen when)"
                                              : L"exited " + historyTime(r.end, true);
        if (it->goneBeforeChildEnded) state += L", before the process it started";
        out(pad + bold(safe(r.name)) + format(L" (%u)", r.pid) + L"  started " + historyTime(r.start, true) + L", " +
            state + L"\n");
        if (!r.commandLine.empty()) out(pad + L"  " + dim(clipped(r.commandLine, lineLimit() - indent - 2)) + L"\n");
        if (!r.origin.detail.empty()) out(pad + L"  " + safe(r.origin.detail) + L"\n");
        if (!r.exact) out(pad + L"  " + dim(L"(found at a sample; its start was not reported as it happened)") + L"\n");
    }
    return readOutcome(problem);
}

Exit cmdMothers(const Args& a) {
    std::wstring dir;
    if (!historyFolder(a, dir)) return Exit::Failed;
    ProcessHistory history;
    std::wstring problem;
    if (!loadHistoryWithNow(dir, history, problem)) return Exit::Failed;
    const std::vector<MotherGroup> groups = history.mothers();
    if (a.has(L"json")) {
        std::vector<std::wstring> items;
        for (const MotherGroup& g : groups) {
            std::vector<std::wstring> children;
            for (const auto& [name, count] : g.children)
                children.push_back(JsonObject().text(L"name", name).number(L"count", count).done());
            items.push_back(JsonObject()
                                .text(L"name", g.name)
                                .flag(L"exits", g.exits)
                                .number(L"runs", g.runs)
                                .text(L"lastSeen", historyTime(g.lastSeen, true))
                                .text(L"restartedBy", originKindName(g.restartedBy.kind))
                                .text(L"restartedByName", g.restartedBy.name)
                                .json(L"children", jsonList(children))
                                .done());
        }
        out(jsonLines(items));
        return readOutcome(problem);
    }
    if (groups.empty() && problem.empty())
        out(L"Nothing in the history starts other programs and leaves, or keeps launching short-lived ones.\n");
    constexpr size_t kChildrenShown = 8;
    for (const MotherGroup& g : groups) {
        out(bold(safe(g.name)) +
            (g.exits ? format(L"  ran %u time%s, for %s each time on average", g.runs, g.runs == 1 ? L"" : L"s",
                              historyDuration(g.typicalLifeSeconds).c_str())
                     : format(L"  stays running and has launched %u short-lived processes", g.runs)) +
            L"; last seen " + historyTime(g.lastSeen, true) + L"\n");
        if (!g.path.empty()) out(L"  " + dim(safe(g.path)) + L"\n");
        std::wstring children;
        for (size_t i = 0; i < g.children.size() && i < kChildrenShown; ++i)
            children += (i ? L", " : L"") + g.children[i].first + format(L" x%u", g.children[i].second);
        if (g.children.size() > kChildrenShown)
            children += format(L", and %zu more", g.children.size() - kChildrenShown);
        out(L"  started: " + safe(children) + L"\n");
        std::wstring again = L"what starts it is not recorded";
        if (g.restartedBy.kind != OriginKind::Unknown && g.restartedBy.kind != OriginKind::Parent) {
            again = L"would be started again by: " + std::wstring(originKindName(g.restartedBy.kind));
            if (!g.restartedBy.name.empty()) again += L" " + g.restartedBy.name;
        }
        if (!g.restartChain.empty()) again += L"   (" + g.restartChain + L")";
        out(L"  " + safe(again) + L"\n");
        if (!g.runningTree.empty()) out(format(L"  %zu of its processes are running now\n", g.runningTree.size()));
    }
    return readOutcome(problem);
}

}   // namespace tw::cli
