// tw ps, tree, top and info: the processes, as a list, a tree, a live view, or one of them in full.
#include "cli/cli.h"

#include <cmath>

#include "core/fileinfo.h"
#include "core/procdetail.h"

namespace tw::cli {
namespace {

std::wstring joined(const std::vector<std::wstring>& list, const wchar_t* separator) {
    std::wstring s;
    for (const std::wstring& x : list)
        s += (s.empty() ? L"" : separator) + x;
    return s;
}

std::wstring flagText(const ProcRow& r) {
    std::wstring f;
    if (r.flags & PF_NotResponding) f += L"hung ";
    if (r.flags & PF_Suspended) f += L"suspended ";
    if (r.flags & PF_Efficiency) f += L"eco ";
    if ((r.flags & PF_Elevated) && !(r.flags & PF_SystemUser)) f += L"elevated ";
    if (r.flags & PF_Wow64) f += L"32-bit ";
    if (r.flags & PF_Protected) f += L"protected ";
    return trim(f);
}

bool passesFilter(const ProcRow& p, const std::wstring& filter, const std::wstring& user) {
    if (!user.empty() && !containsI(p.id->user, user)) return false;
    if (filter.empty()) return true;
    // Our own command line contains the filter text by construction: do not let that match.
    const bool self = p.id->pid == GetCurrentProcessId();
    if (containsI(p.id->name, filter) || (!self && containsI(p.id->commandLine, filter)) ||
        containsI(p.id->user, filter))
        return true;
    if (format(L"%u", p.id->pid) == filter || (p.windowTitle && containsI(*p.windowTitle, filter))) return true;
    if (p.services)
        for (const std::wstring& s : *p.services)
            if (containsI(s, filter)) return true;
    return false;
}

struct SortKey {
    const wchar_t* name;
    double (*figure)(const ProcRow&);              // by a figure, the largest first; or, when null,
    const std::wstring& (*text)(const ProcRow&);   // by a text
};
const SortKey kSortKeys[] = {
    // (what --sort takes: the same names stand in options(), args.cpp)
    {L"cpu", [](const ProcRow& r) { return (double)r.cpu; }, nullptr},
    {L"mem", [](const ProcRow& r) { return (double)r.privateWs; }, nullptr},
    {L"memory", [](const ProcRow& r) { return (double)r.privateWs; }, nullptr},
    {L"io", [](const ProcRow& r) { return (double)r.ioRate(); }, nullptr},
    {L"gpu", [](const ProcRow& r) { return (double)r.gpu; }, nullptr},
    {L"threads", [](const ProcRow& r) { return (double)r.threads; }, nullptr},
    {L"handles", [](const ProcRow& r) { return (double)r.handles; }, nullptr},
    {L"start", [](const ProcRow& r) { return (double)r.id->createTime; }, nullptr},
    {L"pid", [](const ProcRow& r) { return -(double)r.id->pid; }, nullptr},   // (the smallest number first)
    {L"name", nullptr,
     [](const ProcRow& r) -> const std::wstring& {
         return r.id->name;
     }},
    {L"user", nullptr,
     [](const ProcRow& r) -> const std::wstring& {
         return r.id->user;
     }},
};

const SortKey* findSortKey(std::wstring_view name) {
    for (const SortKey& k : kSortKeys)
        if (name == k.name) return &k;
    return nullptr;
}

void sortRows(std::vector<const ProcRow*>& rows, const SortKey& key) {
    std::stable_sort(rows.begin(), rows.end(), [&](const ProcRow* a, const ProcRow* b) {
        return key.figure ? key.figure(*a) > key.figure(*b) : compareI(key.text(*a), key.text(*b)) < 0;
    });
}

// ---------------------------------------------------------------- what is listed
struct Listed {
    const ProcRow* row;
    std::wstring drawing;   // the lines of the tree in front of the name
};

// Depth-first listing with box-drawing prefixes; orphans and PID-reuse victims become roots. A
// process is shown when it or anything below it is wanted. `key` (may be null) orders the children.
std::vector<Listed> buildTree(const Snapshot& snap, const std::vector<const ProcRow*>& keep, const SortKey* key) {
    const std::unordered_set<const ProcRow*> wanted(keep.begin(), keep.end());
    std::unordered_map<const ProcRow*, std::vector<const ProcRow*>> kids;
    std::vector<const ProcRow*> roots;
    for (const ProcRow& p : snap.procs) {
        if (p.flags & PF_Pseudo) continue;
        const ProcRow* parent = snap.parentOf(p);
        (parent && !(parent->flags & PF_Pseudo) ? kids[parent] : roots).push_back(&p);
    }
    if (key) {
        sortRows(roots, *key);
        for (auto& [parent, list] : kids)
            sortRows(list, *key);
    }

    constexpr size_t kNone = (size_t)-1;
    struct Node {
        const ProcRow* row;
        size_t parent;   // its place in the list
        bool shown;
        size_t lastKid;        // the last of its children that is shown
        std::wstring indent;   // what stands in front of its children
    };
    // Every process, a parent before its children. With a list of what is still to be placed
    // instead of recursion, no chain of processes is too long.
    std::vector<Node> nodes;
    nodes.reserve(snap.procs.size());
    std::unordered_set<const ProcRow*> placed;
    std::vector<std::pair<const ProcRow*, size_t>> todo;
    auto place = [&](const ProcRow* root) {
        todo.emplace_back(root, kNone);
        while (!todo.empty()) {
            const auto [row, parent] = todo.back();
            todo.pop_back();
            if (!placed.insert(row).second) continue;
            const size_t at = nodes.size();
            nodes.push_back(Node{row, parent, wanted.count(row) != 0, kNone, {}});
            if (auto it = kids.find(row); it != kids.end())
                for (auto k = it->second.rbegin(); k != it->second.rend(); ++k)
                    todo.emplace_back(*k, at);
        }
    };
    for (const ProcRow* r : roots)
        place(r);
    // Two that name each other as parent and started at the same moment hang from no root: one of them is made one.
    for (const ProcRow& p : snap.procs)
        if (!(p.flags & PF_Pseudo) && !placed.count(&p)) place(&p);

    for (size_t i = nodes.size(); i-- > 0;) {   // backwards: children before their parents, the last child first
        if (!nodes[i].shown || nodes[i].parent == kNone) continue;
        Node& up = nodes[nodes[i].parent];
        up.shown = true;
        if (up.lastKid == kNone) up.lastKid = i;
    }
    std::vector<Listed> listed;
    for (size_t i = 0; i < nodes.size(); ++i) {
        Node& n = nodes[i];
        if (!n.shown) continue;
        if (n.parent == kNone) {
            listed.push_back(Listed{n.row, L""});
            continue;
        }
        const Node& up = nodes[n.parent];
        const bool last = up.lastKid == i;
        listed.push_back(Listed{n.row, up.indent + (last ? L"\u2514\u2500 " : L"\u251C\u2500 ")});
        n.indent = up.indent + (last ? L"   " : L"\u2502  ");
        if (n.indent.size() > 120) n.indent.erase(0, 3);   // (wider than the column long before that)
    }
    return listed;
}

// The rows a listing shows, in their order: filtered, sorted or as a tree, at most `most` (0: all).
std::vector<Listed> chooseRows(const Snapshot& snap, const Args& a, bool tree, size_t most) {
    const std::wstring filter = a.get(L"filter"), user = a.get(L"user");
    std::vector<const ProcRow*> rows;
    for (const ProcRow& p : snap.procs)
        if (!(p.flags & PF_Pseudo) && passesFilter(p, filter, user)) rows.push_back(&p);
    const SortKey* key = findSortKey(a.has(L"sort") ? a.get(L"sort") : std::wstring(tree ? L"" : L"cpu"));
    std::vector<Listed> listed;
    if (tree) {
        listed = buildTree(snap, rows, key);
    } else {
        if (key) sortRows(rows, *key);
        for (const ProcRow* r : rows)
            listed.push_back(Listed{r, L""});
    }
    if (most && listed.size() > most) listed.resize(most);
    return listed;
}

// ---------------------------------------------------------------- how it is written
std::wstring processesAsJson(const std::vector<Listed>& listed) {
    std::vector<std::wstring> items;
    for (const Listed& l : listed) {
        const ProcRow& p = *l.row;
        items.push_back(JsonObject()
                            .number(L"pid", p.id->pid)
                            .number(L"ppid", p.id->ppid)
                            .text(L"name", p.id->name)
                            .text(L"user", p.id->user)
                            .flag(L"userInferred", p.id->userInferred)
                            .number(L"cpu", p.cpu)
                            .number(L"memory", (double)p.privateWs)
                            .number(L"workingSet", (double)p.workingSet)
                            .number(L"commit", (double)p.commit)
                            .number(L"ioReadRate", p.ioReadRate)
                            .number(L"ioWriteRate", p.ioWriteRate)
                            .number(L"gpu", p.gpu)
                            .number(L"threads", p.threads)
                            .number(L"handles", p.handles)
                            .number(L"session", p.id->session)
                            .text(L"started", fmtFileTime(p.id->createTime))
                            .text(L"status", flagText(p))
                            .text(L"path", p.id->path)
                            .text(L"commandLine", p.id->commandLine)
                            .text(L"windowTitle", p.windowTitle ? *p.windowTitle : std::wstring())
                            .text(L"services", p.services ? joined(*p.services, L",") : std::wstring())
                            .done());
    }
    return jsonLines(items);
}

std::wstring processesAsCsv(const std::vector<Listed>& listed) {
    std::wstring text = L"PID,PPID,Name,User,CPU %,Memory,Threads,Handles,I/O read B/s,I/O write B/s,GPU "
                        L"%,Started,Status,Command line,User assumed\r\n";
    for (const Listed& l : listed) {
        const ProcRow& p = *l.row;
        text += format(L"%u,%u,", p.id->pid, p.id->ppid);
        text += csvField(p.id->name) + L"," + csvField(p.id->user);
        text += format(L",%.1f,%llu,%u,%u,%.0f,%.0f,%.1f,", p.cpu, p.privateWs, p.threads, p.handles, p.ioReadRate,
                       p.ioWriteRate, p.gpu);
        text += fmtFileTime(p.id->createTime) + L"," + csvField(flagText(p)) + L"," + csvField(p.id->commandLine) +
                L"," + (p.id->userInferred ? L"yes" : L"no") + L"\r\n";
    }
    return text;
}

// On a console every line stops one short of the right edge (so it cannot wrap) and erases whatever
// an earlier, longer line left behind it: live views redraw in place.
std::wstring processesAsTable(const std::vector<Listed>& listed, bool tree, bool commands) {
    const int nameWidth = tree ? 44 : 28;
    constexpr int kNameAtLeast = 20;   // what the drawing of a deep tree leaves for the name
    const Table table({{L"PID", 7, true},
                       {L"NAME", nameWidth, false, 1},
                       {L"CPU%", 7, true},
                       {L"MEMORY", 10, true},
                       {L"I/O", 11, true},
                       {L"THR", 6, true},
                       {L"HANDLES", 9, true},
                       {L"USER", 14, false, 2},
                       {L"STATUS", 14},
                       {commands ? L"COMMAND" : L"TITLE / SERVICES"}});
    const int limit = lineLimit();
    const wchar_t* eol = redrawsInPlace() ? L"\x1b[K\n" : L"\n";
    const size_t drawingAtMost = (size_t)(nameWidth - kNameAtLeast);
    std::wstring text = bold(table.header(limit)) + eol;
    for (const Listed& l : listed) {
        const ProcRow& p = *l.row;
        const std::wstring drawing = l.drawing.size() <= drawingAtMost
                                         ? l.drawing
                                         : L"\u2026" + l.drawing.substr(l.drawing.size() - (drawingAtMost - 1));
        std::wstring extra;
        if (commands)
            extra = p.id->commandLine;
        else if (p.windowTitle)
            extra = *p.windowTitle;
        else if (p.services)
            extra = joined(*p.services, L", ");
        text +=
            table.row({format(L"%u", p.id->pid), drawing + p.id->name, fmtNumber(p.cpu, 1), fmtBytes(p.privateWs),
                       p.ioRate() >= 1 ? fmtRate(p.ioRate()) : L"-", format(L"%u", p.threads), format(L"%u", p.handles),
                       p.id->user + (p.id->userInferred ? L"?" : L""), flagText(p), extra},
                      limit);
        text += eol;
    }
    return text;
}

std::wstring listing(const Snapshot& snap, const Args& a, bool tree) {
    const std::vector<Listed> listed = chooseRows(snap, a, tree, (size_t)a.num(L"top", 0));
    if (a.has(L"json")) return processesAsJson(listed);
    if (a.has(L"csv")) return processesAsCsv(listed);
    return processesAsTable(listed, tree, a.has(L"cmd"));
}

Exit listProcesses(const Args& a, bool tree) {
    // (collecting GPU figures takes seconds: only where they decide something)
    const bool gpu = a.get(L"sort") == L"gpu";
    if (!a.has(L"watch")) {
        const auto snap = lookOnce(kRatesMs, gpu);
        if (!snap) return Exit::Failed;
        out(listing(*snap, a, tree));
        return Exit::Ok;
    }
    const LiveScope live;
    leaveStartFolder();
    const DWORD pause = (DWORD)a.num(L"watch", 2) * 1000;
    Sampler sampler;
    sampler.setGpuEnabled(gpu);
    sampler.sample();
    while (sleepOrStop(pause)) {
        const auto snap = sampler.sample();
        if (!snap->valid) continue;   // (no list this time: what is shown stays)
        // One write per refresh, so that the screen never shows a half-drawn frame.
        out((redrawsInPlace() ? L"\x1b[H\x1b[J" : L"") + listing(*snap, a, tree));
    }
    return Exit::Ok;
}

// One screen of `tw top`: the machine in four lines, then as many processes as fit.
std::wstring topFrame(const Snapshot& snap, const Args& a) {
    // the four, a blank one, the header of the table, and the line the cursor is left on
    constexpr int kOtherLines = 7;
    const SystemStats& s = snap.sys;
    const int limit = lineLimit();
    std::wstring frame = redrawsInPlace() ? L"\x1b[H" : L"";
    auto line = [&](const std::wstring& l, bool strong = false) {
        const std::wstring shown = prefix(safe(l), limit);
        frame += (strong ? bold(shown) : shown) + (redrawsInPlace() ? L"\x1b[K\n" : L"\n");
    };
    std::wstring title =
        L"Task Warden top  \u2022  " + s.info->machineName + L"  \u2022  up " + fmtDuration(s.cpu.uptimeSec);
    title += format(L"  \u2022  %u processes, %u threads", snap.totals.processes, snap.totals.threads);
    line(title, true);
    constexpr int kPercentWidth = 6;   // "100.0%"
    const auto gauge = [](float pct) {
        return meter(pct, 30) + L" " + fit(fmtPercent(pct), kPercentWidth, true) + L"   ";
    };
    line(L"CPU    " + gauge(s.cpu.usage) + fmtFrequency(s.cpu.currentMHz));
    line(L"Memory " + gauge(s.mem.usedPct) + fmtBytes(s.mem.used) + L" of " + fmtBytes(s.mem.total));
    std::wstring io;
    for (const DiskStats& d : s.disks)
        io += format(L"Disk %u ", d.index) + fmtPercent(d.activePct, 0) + L"   ";
    for (const NetStats& n : s.nets)
        io += n.name + L" \u2193" + fmtBitRate(n.recvBps * 8) + L" \u2191" + fmtBitRate(n.sendBps * 8) + L"   ";
    for (const GpuStats& g : s.gpus)
        io += L"GPU " + fmtPercent(g.usage, 0) + L"   ";
    line(trim(io));
    line(L"");
    const size_t room = (size_t)std::max(3, consoleHeight() - kOtherLines), asked = (size_t)a.num(L"top", 0);
    frame += processesAsTable(chooseRows(snap, a, false, asked ? std::min(asked, room) : room), false, a.has(L"cmd"));
    if (redrawsInPlace()) frame += L"\x1b[J";
    return frame;
}

// ---------------------------------------------------------------- one process
struct Fact {
    const wchar_t* name;
    std::wstring value;   // empty: not known, not shown
};

std::wstring signatureText(const SignatureInfo& sig) {
    switch (sig.state) {
        case SignState::Valid: return L"Valid: " + sig.signer;
        case SignState::Unsigned: return L"Not signed";
        case SignState::Invalid: return L"INVALID " + sig.signer;
        default: return L"Could not verify";
    }
}

std::vector<Fact> factsAbout(const Snapshot& snap, const ProcRow& p) {
    const ProcIdentity& id = *p.id;
    std::vector<Fact> facts;
    auto add = [&](const wchar_t* name, std::wstring value) {
        facts.push_back(Fact{name, std::move(value)});
    };
    VersionInfo vi;
    if (!id.path.empty()) readVersionInfo(id.path, vi);
    add(L"Description", vi.description);
    add(L"Company", vi.company);
    add(L"Version", vi.fileVersion);
    add(L"Image path", id.path);
    add(L"Command line", id.commandLine);
    std::vector<EnvVar> env;
    std::wstring cwd;
    readEnvironment(p.ref(), env, cwd);   // (no answer is no fact: other users' processes do not tell)
    add(L"Current directory", cwd);
    if (p.windowTitle) add(L"Window title", *p.windowTitle);
    std::wstring user = id.domain.empty() ? id.user : id.domain + L"\\" + id.user;
    if (id.userInferred) user += L"   (assumed from the program file)";
    add(L"User", user);
    add(L"Session", format(L"%u", id.session));
    if (id.ppid) {
        const ProcRow* parent = snap.parentOf(p);
        add(L"Parent",
            parent ? format(L"%s (PID %u)", parent->id->name.c_str(), id.ppid) : format(L"PID %u (exited)", id.ppid));
    }
    add(L"Started", fmtFileTime(id.createTime));
    // (It can have started after the sample was dated, and clocks are set back.)
    if (id.createTime)
        add(L"Running for",
            fmtDurationShort(snap.time > id.createTime ? (double)(snap.time - id.createTime) / 1e7 : 0));
    add(L"Architecture", archName(id.arch));
    add(L"Integrity", integrityName(id.integrity));
    add(L"Status", flagText(p));
    add(L"Protection", id.protection);
    add(L"Package", id.packageFullName);
    add(L"Priority", std::wstring(priorityClassName(p.priorityClass)) + format(L" (base %d)", p.basePriority));
    add(L"CPU", fmtPercent(p.cpu) + L"   time " + fmtCpuTime(p.cpuTime()));
    add(L"Memory", fmtBytes(p.privateWs) + L" private   working set " + fmtBytes(p.workingSet) + L" (peak " +
                       fmtBytes(p.peakWorkingSet) + L")   commit " + fmtBytes(p.commit));
    add(L"I/O", L"read " + fmtBytes(p.ioReadBytes) + L"   written " + fmtBytes(p.ioWriteBytes) + L"   now " +
                    fmtRate(p.ioRate()));
    add(L"Threads / handles", format(L"%u / %u", p.threads, p.handles));
    if (p.gpu > 0 || p.gpuDedicated) add(L"GPU", fmtPercent(p.gpu) + L"   dedicated " + fmtBytes(p.gpuDedicated));
    if (p.services) add(L"Services", joined(*p.services, L", "));
    if (!id.path.empty()) add(L"Signature", signatureText(verifySignature(id.path)));
    std::vector<std::wstring> kids;
    for (const ProcRow& c : snap.procs)
        if (snap.parentOf(c) == &p) kids.push_back(format(L"%s (%u)", c.id->name.c_str(), c.id->pid));
    add(L"Children", joined(kids, L", "));
    return facts;
}

}   // namespace

std::wstring meter(float pct, int width) {
    const int filled = std::clamp((int)std::lround(pct / 100.f * (float)width), 0, width);
    return L"[" + std::wstring((size_t)filled, L'\u2588') + std::wstring((size_t)(width - filled), L'\u2591') + L"]";
}

Exit cmdPs(const Args& a) {
    return listProcesses(a, a.has(L"tree"));
}
Exit cmdTree(const Args& a) {
    return listProcesses(a, true);
}

Exit cmdTop(const Args& a) {
    if (!consoleWidth()) {
        err(L"top draws on a console, and the output is not one; for a file or a pipe there is: tw ps --watch");
        return Exit::Failed;
    }
    const LiveScope live;
    leaveStartFolder();
    const DWORD pause = (DWORD)a.num(L"watch", 1) * 1000;
    Sampler sampler;
    sampler.sample();
    if (!sleepOrStop(500)) return Exit::Ok;   // (the first figures come soon, whatever the interval)
    hideCursor();
    do {
        const auto snap = sampler.sample();
        if (snap->valid) out(topFrame(*snap, a));   // (no list this time: what is shown stays)
    } while (sleepOrStop(pause));
    return Exit::Ok;
}

Exit cmdInfo(const Args& a) {
    const Target t = findTarget(a.pos[0], kRatesMs, true);
    if (!t.row) return Exit::Failed;
    std::wstring text = bold(safe(format(L"%s  (PID %u)", t.row->id->name.c_str(), t.row->id->pid))) + L"\n";
    for (const Fact& f : factsAbout(*t.snap, *t.row))
        if (!f.value.empty()) text += fit(f.name, 22) + safe(f.value) + L"\n";
    out(text);
    return Exit::Ok;
}

}   // namespace tw::cli
