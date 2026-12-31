#include "views/detail_tabs.h"

#include <cmath>

#include "core/netconn.h"
#include "core/nt.h"
#include "views/proc_columns.h"
#include "views/proc_info.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr DetailTabInfo kTabs[kDetailTabs] = {
    {L"Overview", true}, {L"Threads", true},      {L"Modules", false},  {L"Handles", false},
    {L"Network", true},  {L"Environment", false}, {L"Security", false}, {L"Windows", true},
};

template <class Col>
TableColumn column(Col id, const wchar_t* title, float width, Align align = Align::Left, bool descendingFirst = false) {
    return gridColumn(static_cast<int>(id), title, width, align, descendingFirst);
}

// "kernel32.dll+0x1A2B0": the module an address lies in and how far into it.
std::wstring moduleOffset(u64 address, const std::vector<ModuleInfo>& modules) {
    if (!address) return {};
    for (const ModuleInfo& m : modules)
        if (address >= m.base && address - m.base < m.size)
            return format(L"%s+0x%llX", m.name.c_str(), address - m.base);
    return format(L"0x%llX", address);
}

}   // namespace

const DetailTabInfo& detailTabInfo(DetailTab tab) {
    return kTabs[static_cast<int>(tab)];
}

// ================================================================ columns
void setUpColumns(DetailTab tab, Grid& list) {
    constexpr Align Right = Align::Right;
    switch (tab) {
        case DetailTab::Overview:
            list.setColumns(
                {column(OverviewCol::Property, L"Property", 190), column(OverviewCol::Value, L"Value", 420)});
            list.stretchColumn(static_cast<int>(OverviewCol::Value));
            break;
        case DetailTab::Threads:
            list.setColumns({column(ThreadCol::Tid, L"TID", 70, Right), column(ThreadCol::Cpu, L"CPU", 66, Right, true),
                             column(ThreadCol::State, L"State", 96), column(ThreadCol::WaitReason, L"Wait reason", 130),
                             column(ThreadCol::Priority, L"Priority", 66, Right, true),
                             column(ThreadCol::StartAddress, L"Start address", 260),
                             column(ThreadCol::Switches, L"Switches/s", 86, Right, true),
                             column(ThreadCol::CpuTime, L"CPU time", 96, Right, true),
                             column(ThreadCol::Started, L"Started", 140)});
            list.initialSort(static_cast<int>(ThreadCol::Cpu), true);
            break;
        case DetailTab::Modules:
            list.setColumns({column(ModuleCol::Name, L"Module", 190), column(ModuleCol::Base, L"Base", 140, Right),
                             column(ModuleCol::Size, L"Size", 84, Right, true),
                             column(ModuleCol::Description, L"Description", 240),
                             column(ModuleCol::Company, L"Company", 170), column(ModuleCol::Version, L"Version", 120),
                             column(ModuleCol::Path, L"Path", 420)});
            break;
        case DetailTab::Handles:
            list.setColumns({column(HandleCol::Type, L"Type", 120), column(HandleCol::Name, L"Name", 620),
                             column(HandleCol::Handle, L"Handle", 90, Right),
                             column(HandleCol::Access, L"Access", 100, Right)});
            list.stretchColumn(static_cast<int>(HandleCol::Name));
            list.initialSort(static_cast<int>(HandleCol::Type));
            break;
        case DetailTab::Network:
            list.setColumns(
                {column(SocketCol::Protocol, L"Protocol", 80), column(SocketCol::LocalAddress, L"Local address", 220),
                 column(SocketCol::LocalPort, L"Local port", 86, Right),
                 column(SocketCol::RemoteAddress, L"Remote address", 240),
                 column(SocketCol::RemotePort, L"Remote port", 92, Right), column(SocketCol::State, L"State", 120)});
            break;
        case DetailTab::Environment:
            list.setColumns({column(VariableCol::Name, L"Variable", 240), column(VariableCol::Value, L"Value", 640)});
            list.stretchColumn(static_cast<int>(VariableCol::Value));
            break;
        case DetailTab::Security:
            list.setColumns({column(SecurityCol::Category, L"Category", 100), column(SecurityCol::Name, L"Name", 330),
                             column(SecurityCol::Value, L"Value", 480)});
            list.stretchColumn(static_cast<int>(SecurityCol::Value));
            break;
        case DetailTab::Windows:
            list.setColumns({column(WindowCol::Title, L"Title", 340), column(WindowCol::Class, L"Class", 220),
                             column(WindowCol::Handle, L"Handle", 110, Right), column(WindowCol::State, L"State", 120),
                             column(WindowCol::Thread, L"Thread", 70, Right),
                             column(WindowCol::Size, L"Size", 110, Right)});
            list.stretchColumn(static_cast<int>(WindowCol::Title));
            break;
        case DetailTab::Count: break;
    }
}

// ================================================================ from the sample
std::vector<GridRow> overviewRows(const ProcRow& p, const Snapshot& s, const FileFacts& file) {
    const ProcIdentity& id = *p.id;
    std::vector<GridRow> rows;
    auto add = [&](const wchar_t* property, std::wstring value) -> GridRow* {
        if (value.empty()) return nullptr;
        GridRow& r = rows.emplace_back();
        r.key = textKey(property);
        setCell(r, OverviewCol::Property, property);
        setCell(r, OverviewCol::Value, std::move(value));
        return &r;
    };
    add(L"Description", file.description);
    add(L"Company", file.company);
    add(L"Version", file.version);
    add(L"Image path", id.path);
    add(L"Command line", id.commandLine);
    if (p.windowTitle) add(L"Window title", *p.windowTitle);
    if (p.services) add(L"Services", joined(*p.services));
    add(L"User", userLabel(id) + (id.userInferred ? L"  (assumed)" : L""));
    add(L"Session", format(L"%u", id.session));
    if (id.ppid) {
        const ProcRow* parent = s.parentOf(p);
        GridRow* r = add(L"Parent", parent ? format(L"%s (PID %u)", parent->id->name.c_str(), id.ppid)
                                           : format(L"PID %u (exited)", id.ppid));
        if (r && parent) r->data = id.ppid;
    }
    add(L"Started", fmtFileTime(id.createTime));
    if (id.createTime) add(L"Running for", fmtDurationShort(ageSeconds(id, s.time)));
    add(L"Type", kindName(p.kind));
    add(L"Architecture", archName(id.arch));
    add(L"Integrity", integrityName(id.integrity));
    if (!(p.flags & PF_NoAccess)) add(L"Elevated", (p.flags & PF_Elevated) ? L"Yes" : L"No");
    add(L"Protection", id.protection);
    add(L"Package", id.packageFullName);
    add(L"Priority", std::wstring(priorityClassName(p.priorityClass)) + format(L" (base %d)", p.basePriority));
    add(L"CPU time", fmtCpuTime(p.cpuTime()) + L"  (kernel " + fmtCpuTime(p.kernelTime) + L", user " +
                         fmtCpuTime(p.userTime) + L")");
    add(L"Memory (private working set)", fmtBytes(p.privateWs));
    add(L"Working set", fmtBytes(p.workingSet) + L"  (peak " + fmtBytes(p.peakWorkingSet) + L")");
    add(L"Commit size", fmtBytes(p.commit) + L"  (peak " + fmtBytes(p.peakCommit) + L")");
    add(L"Virtual size", fmtBytes(p.virtualSize));
    add(L"Kernel pools", L"paged " + fmtBytes(p.pagedPool) + L", non-paged " + fmtBytes(p.nonPagedPool));
    add(L"I/O total", L"read " + fmtBytes(p.ioReadBytes) + L" (" + fmtCount(p.ioReadOps) + L" ops), written " +
                          fmtBytes(p.ioWriteBytes) + L" (" + fmtCount(p.ioWriteOps) + L" ops)");
    add(L"Threads / handles", fmtCount(p.threads) + L" / " + fmtCount(p.handles));
    if (p.gdiObjects || p.userObjects)
        add(L"GDI / USER objects", fmtCount(p.gdiObjects) + L" / " + fmtCount(p.userObjects));
    if (p.gpuDedicated || p.gpuShared)
        add(L"GPU memory", L"dedicated " + fmtBytes(p.gpuDedicated) + L", shared " + fmtBytes(p.gpuShared));
    if (p.flags & PF_NoAccess) add(L"Access", L"Limited: this process cannot be opened without administrator rights");
    return rows;
}

std::vector<GridRow> threadRows(const std::vector<ThreadRow>& threads, const std::vector<ModuleInfo>& modules) {
    std::vector<GridRow> rows;
    rows.reserve(threads.size());
    for (const ThreadRow& t : threads) {
        GridRow& r = rows.emplace_back();
        r.key = t.tid;
        r.data = t.tid;
        // (A counter that starts again between two samples gives a rate that is no number of switches.)
        const double switches =
            std::isfinite(t.contextSwitchesPerSec) ? std::max(0.0, (double)t.contextSwitchesPerSec) : 0.0;
        const bool waiting = t.state == nt::ThreadStateWaiting;
        setCell(r, ThreadCol::Tid, format(L"%u", t.tid), t.tid);
        setCell(r, ThreadCol::Cpu, fmtPct(t.cpu), t.cpu);
        setCell(r, ThreadCol::State, nt::threadStateName(t.state));
        setCell(r, ThreadCol::WaitReason, waiting ? nt::waitReasonName(t.waitReason) : L"");
        setCell(r, ThreadCol::Priority, format(L"%d", t.priority), t.priority);
        setCell(r, ThreadCol::StartAddress, moduleOffset(t.startAddress, modules));
        setCell(r, ThreadCol::Switches, fmtCount((u64)switches), switches);
        setCell(r, ThreadCol::CpuTime, fmtCpuTime(t.kernelTime + t.userTime), (double)(t.kernelTime + t.userTime));
        setCell(r, ThreadCol::Started, fmtFileTime(t.createTime), (double)t.createTime);
        r.style(static_cast<int>(ThreadCol::Cpu)).heat = threadHeat(t.cpu);
        r.dim = waiting && t.waitReason == nt::WaitReasonSuspended;
    }
    return rows;
}

// ================================================================ read on a worker
namespace {

// Takes over how a reading went.
void note(TabContent& out, const InspectResult& how) {
    out.error = how.message;
    out.denied = how.failure == InspectFailure::AccessDenied;
    out.incomplete = how.incomplete;
}

TabContent readModules(const ProcRef& target, const std::function<bool()>& stop) {
    TabContent out;
    note(out, enumModules(target, out.modules));
    for (size_t i = 0; i < out.modules.size() && !stop(); ++i) {   // (each one means opening a file)
        const ModuleInfo& m = out.modules[i];
        VersionInfo version;
        readVersionInfo(m.path, version);
        GridRow& r = out.rows.emplace_back();
        r.key = m.base;
        r.data = i;
        setCell(r, ModuleCol::Name, m.name);
        setCell(r, ModuleCol::Base, format(L"0x%llX", m.base), (double)m.base);
        setCell(r, ModuleCol::Size, fmtBytes(m.size), (double)m.size);
        setCell(r, ModuleCol::Description, version.description);
        setCell(r, ModuleCol::Company, version.company);
        setCell(r, ModuleCol::Version, version.fileVersion);
        setCell(r, ModuleCol::Path, m.path);
    }
    return out;
}

TabContent readHandles(const ProcRef& target, const std::function<bool()>& stop) {
    TabContent out;
    HandleQuery q;
    q.pid = target.pid;
    q.created = target.created;
    q.namedOnly = true;
    q.cancelled = stop;
    note(out, enumHandles(q, out.handles));
    out.rows.reserve(out.handles.size());
    for (size_t i = 0; i < out.handles.size(); ++i) {
        const HandleInfo& h = out.handles[i];
        GridRow& r = out.rows.emplace_back();
        r.key = h.handle;
        r.data = i;
        setCell(r, HandleCol::Type, h.type);
        setCell(r, HandleCol::Name, h.name);
        setCell(r, HandleCol::Handle, format(L"0x%llX", h.handle), (double)h.handle);
        setCell(r, HandleCol::Access, format(L"0x%08X", h.access), (double)h.access);
    }
    return out;
}

TabContent readSockets(const ProcRef& target) {
    TabContent out;
    u32 error = 0;
    const std::vector<Connection> all = enumConnections(&error);
    // (Not every table could be read: that nothing is listed then does not mean that there is nothing.)
    if (error) out.incomplete = L"Windows did not give the whole list: " + errorMessage(error);
    for (const Connection& c : all) {
        if (c.pid != target.pid) continue;
        GridRow& r = out.rows.emplace_back();
        r.key = c.key();
        setCell(r, SocketCol::Protocol, protoName(c.proto));
        setCell(r, SocketCol::LocalAddress, connLocalAddress(c));
        setCell(r, SocketCol::LocalPort, format(L"%u", c.localPort), c.localPort);
        setCell(r, SocketCol::RemoteAddress, connRemoteAddress(c));
        setCell(r, SocketCol::RemotePort, c.remotePort ? format(L"%u", c.remotePort) : L"", c.remotePort);
        setCell(r, SocketCol::State, c.isTcp() ? tcpStateName(c.state) : L"");
    }
    return out;
}

TabContent readVariables(const ProcRef& target) {
    TabContent out;
    std::vector<EnvVar> variables;
    std::wstring folder;
    note(out, readEnvironment(target, variables, folder));
    auto add = [&](std::wstring name, std::wstring value) {
        GridRow& r = out.rows.emplace_back();
        r.key = out.rows.size();   // (by position: a program may have the same name in its environment twice)
        setCell(r, VariableCol::Name, std::move(name));
        setCell(r, VariableCol::Value, std::move(value));
    };
    if (!folder.empty()) add(L"(current directory)", folder);
    for (EnvVar& v : variables)
        add(std::move(v.name), std::move(v.value));
    return out;
}

TabContent readSecurity(const ProcRef& target) {
    TabContent out;
    auto add = [&](const wchar_t* category, std::wstring name, std::wstring value) {
        GridRow& r = out.rows.emplace_back();
        r.key = out.rows.size();
        setCell(r, SecurityCol::Category, category);
        setCell(r, SecurityCol::Name, std::move(name));
        setCell(r, SecurityCol::Value, std::move(value));
    };
    // What Windows would not say must not read as "no".
    auto say = [](bool known, bool value, const wchar_t* yes = L"Yes", const wchar_t* no = L"No") {
        return std::wstring(!known ? L"(not available)" : value ? yes : no);
    };

    TokenInfo token;
    const InspectResult tokenRead = readToken(target, token);
    ProcessExtra extra;
    const InspectResult extraRead = readProcessExtra(target, extra);
    if (tokenRead.ok()) {
        add(L"Token", L"User", token.user);
        add(L"Token", L"User SID", token.userSid);
        add(L"Token", L"Integrity level", token.integrity);
        add(L"Token", L"Elevation", token.elevationType);
        add(L"Token", L"Session", token.known.sessionId ? format(L"%u", token.sessionId) : L"(not available)");
        add(L"Token", L"UAC virtualization", say(token.known.virtualized, token.virtualized));
        add(L"Token", L"AppContainer",
            token.appContainer && !token.appContainerSid.empty() ? token.appContainerSid
                                                                 : say(token.known.appContainer, token.appContainer));
        if (!token.logonSid.empty()) add(L"Token", L"Logon SID", token.logonSid);
    } else if (extraRead.ok()) {
        add(L"Token", L"(could not be read)", tokenRead.message);
    } else {
        note(out, tokenRead);
        return out;
    }
    if (extraRead.ok()) {
        const auto& known = extra.known;
        const wchar_t* const on = L"Enabled";
        const wchar_t* const off = L"Disabled";
        add(L"Mitigation", L"DEP (data execution prevention)",
            say(known.dep, extra.dep, extra.depPermanent ? L"Enabled (permanent)" : on, off));
        add(L"Mitigation", L"ASLR",
            say(known.aslr, extra.aslr, extra.highEntropyAslr ? L"Enabled (high entropy)" : on, off));
        add(L"Mitigation", L"Control Flow Guard", say(known.cfg, extra.cfg, on, off));
        add(L"Mitigation", L"Shadow stacks (CET)", say(known.cet, extra.cet, on, off));
        add(L"Mitigation", L"Dynamic code prohibited", say(known.dynamicCode, extra.dynamicCodeProhibited));
        add(L"Mitigation", L"Win32k system calls disabled", say(known.win32k, extra.win32kDisabled));
        if (!extra.dpiAwareness.empty()) add(L"Process", L"DPI awareness", extra.dpiAwareness);
        add(L"Process", L"In a job object", say(known.job, extra.isInJob));
        add(L"Process", L"Being debugged", say(known.debugged, extra.beingDebugged));
        constexpr const wchar_t* const kIoPriorities[] = {L"Very low", L"Low", L"Normal", L"High", L"Critical"};
        add(L"Process", L"I/O priority",
            known.ioPriority && extra.ioPriority < std::size(kIoPriorities) ? kIoPriorities[extra.ioPriority]
                                                                            : L"(not available)");
        add(L"Process", L"Memory priority",
            known.pagePriority ? format(L"%u", extra.pagePriority) : L"(not available)");
        if (known.affinity && extra.affinityMask)
            add(L"Process", L"Affinity mask", format(L"0x%llX", extra.affinityMask));
    }
    for (const TokenInfo::Group& g : token.groups)
        add(L"Group", g.name.empty() ? g.sid : g.name, g.flags);
    for (const TokenInfo::Privilege& p : token.privileges)
        add(L"Privilege", p.name,
            std::wstring(p.enabled ? L"Enabled" : L"Disabled") +
                (p.description.empty() ? L"" : L"  \u2014  " + p.description));
    return out;
}

TabContent readWindows(const ProcRef& target) {
    TabContent out;
    std::vector<WindowInfo> windows;
    note(out, enumProcessWindows(target, windows, false));
    for (const WindowInfo& w : windows) {
        GridRow& r = out.rows.emplace_back();
        const u64 handle = (u64)(ULONG_PTR)w.hwnd;
        r.key = handle;
        r.data = out.windows.size();
        r.dim = !w.visible;
        setCell(r, WindowCol::Title, w.title.empty() ? L"(no title)" : w.title);
        setCell(r, WindowCol::Class, w.className);
        setCell(r, WindowCol::Handle, format(L"0x%llX", handle), (double)handle);
        setCell(r, WindowCol::State, w.hung ? L"Not responding" : w.visible ? L"Visible" : L"Hidden");
        setCell(r, WindowCol::Thread, format(L"%u", w.tid), w.tid);
        setCell(r, WindowCol::Size, format(L"%d \u00D7 %d", w.rect.right - w.rect.left, w.rect.bottom - w.rect.top));
        out.windows.push_back(w.hwnd);
    }
    return out;
}

}   // namespace

TabContent readTab(DetailTab tab, const ProcRef& target, const std::function<bool()>& stop) {
    switch (tab) {
        case DetailTab::Modules: return readModules(target, stop);
        case DetailTab::Handles: return readHandles(target, stop);
        case DetailTab::Network: return readSockets(target);
        case DetailTab::Environment: return readVariables(target);
        case DetailTab::Security: return readSecurity(target);
        case DetailTab::Windows: return readWindows(target);
        default: return {};   // (made from the sample)
    }
}

}   // namespace app
