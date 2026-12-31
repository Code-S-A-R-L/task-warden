// Tests for core/history: what started a process, who its ancestors are, what is kept on disk and
// for how long, and what becomes of files that somebody else has written.
//
// The recorder is given its facts about the machine by this program (ProcessHistory::Sources): no
// real process, service, task or startup entry is looked at, and nothing is switched off - what
// "disable what starts it" would do is only decided here, never done. The process ids are ones that
// Windows does not hand out. Files are written to a folder of its own under %TEMP%, removed at the end.
#include "harness.h"

#include "core/etw.h"
#include "core/fileinfo.h"
#include "core/hardening.h"
#include "core/history.h"

#include <sddl.h>

using namespace tests;

// ================================================================ running out of memory
// The allocation this many from now (on this thread) fails. Negative: none does.
namespace {
thread_local long g_failIn = -1;
}
void* operator new(size_t size) {
    if (g_failIn >= 0 && g_failIn-- == 0) throw std::bad_alloc();
    if (void* p = malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
    free(p);
}
void operator delete(void* p, size_t) noexcept {
    free(p);
}

namespace {

constexpr u64 kSecond = kFileTimeSecond;
constexpr u64 kDay = 86'400 * kSecond;

std::wstring counted(size_t n, const wchar_t* what) {
    return format(L"%zu %s", n, what);
}

// ================================================================ a folder of our own
// Made the way the program makes the folder of its history: with administrator rights, one that only
// administrators can write to, since it would not believe any other.
class HistoryFolder {
public:
    HistoryFolder() : outer_(L"history"), path(outer_.file(L"files")) {
        const std::wstring problem = hist::prepareFolder(path);
        if (!problem.empty()) abandon(L"no folder for the history: " + problem);
    }
    std::wstring file(const std::wstring& name) const { return path + L"\\" + name; }
    std::vector<std::wstring> files(const wchar_t* pattern) const {
        std::vector<std::wstring> out;
        WIN32_FIND_DATAW fd{};
        const HANDLE find = FindFirstFileW(file(pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return out;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(fd.cFileName);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        std::sort(out.begin(), out.end());
        return out;
    }
    void write(const std::wstring& name, std::string_view bytes) const { writeFile(file(name), bytes); }
    std::string read(const std::wstring& name) const {
        const Handle f(CreateFileW(file(name).c_str(), GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                                   nullptr));
        std::string bytes(f ? GetFileSize(f.get(), nullptr) : 0, '\0');
        DWORD got = 0;
        if (f && !bytes.empty()) ReadFile(f.get(), bytes.data(), (DWORD)bytes.size(), &got, nullptr);
        bytes.resize(got);
        return bytes;
    }
    // Every file with its size and the time it was last written.
    std::wstring inventory(const wchar_t* pattern = L"*") const {
        std::wstring out;
        for (const std::wstring& name : files(pattern)) {
            WIN32_FILE_ATTRIBUTE_DATA a{};
            GetFileAttributesExW(file(name).c_str(), GetFileExInfoStandard, &a);
            out += name + format(L" %u %llu; ", a.nFileSizeLow, fileTimeToU64(a.ftLastWriteTime));
        }
        return out;
    }
    u64 historyBytes() const {
        u64 total = 0;
        for (const std::wstring& name : files(L"processes-*")) {
            WIN32_FILE_ATTRIBUTE_DATA a{};
            if (GetFileAttributesExW(file(name).c_str(), GetFileExInfoStandard, &a)) total += a.nFileSizeLow;
        }
        return total;
    }

private:
    const TempFolder outer_;   // (first: it is there before what is in it, and gone after)

public:
    const std::wstring path;
};

std::wstring joined(const std::vector<std::wstring>& list) {
    std::wstring out;
    for (const std::wstring& s : list)
        out += (out.empty() ? L"" : L" ") + s;
    return out;
}

// ================================================================ made-up processes
u64 timeOf(WORD year, WORD month, WORD day, WORD hour = 12) {
    SYSTEMTIME st{};
    st.wYear = year;
    st.wMonth = month;
    st.wDay = day;
    st.wHour = hour;
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    return fileTimeToU64(ft);
}

std::wstring inWindows(const wchar_t* place) {
    return windowsDir() + L"\\" + place;
}

ProcRecord rec(u32 pid, const std::wstring& path, const std::wstring& cmd = L"", u32 ppid = 0) {
    ProcRecord r;
    r.pid = pid;
    r.ppid = ppid;
    r.path = path.find(L'\\') == std::wstring::npos ? L"C:\\Programs\\" + path : path;
    r.name = baseName(path);
    r.commandLine = cmd;
    r.start = 1;
    return r;
}

ProcRecord recorded(u32 pid, u64 start, const std::wstring& name, const std::wstring& cmd = L"") {
    ProcRecord r = rec(pid, name, cmd);
    r.start = start;
    r.id = recordId(start, pid);
    return r;
}

StartupItem item(StartupItem::Source source, const wchar_t* name, const std::wstring& image,
                 const std::wstring& command, const wchar_t* where) {
    StartupItem it;
    it.source = source;
    it.name = name;
    it.valueName = name;
    it.imagePath = image;
    it.command = command;
    it.location = where;
    it.keyPath = source == StartupItem::Source::ScheduledTask ? where : L"";
    return it;
}

ProcLife life(ProcLife::What what, u64 time, u32 pid, u32 ppid, const wchar_t* name, const std::wstring& cmd = L"",
              u32 creator = 0, u32 exitCode = 0) {
    ProcLife l;
    l.what = what;
    l.time = time;
    l.pid = pid;
    l.ppid = ppid;
    l.creatorPid = creator;
    l.session = 1;
    l.exitCode = exitCode;
    l.imageName = name;
    l.commandLine = cmd;
    return l;
}
constexpr auto Start = ProcLife::What::Start, End = ProcLife::What::End, Running = ProcLife::What::Running;

ProcRow row(u32 pid, u32 ppid, u64 created, const std::wstring& name) {
    auto id = std::make_shared<ProcIdentity>();
    id->pid = pid;
    id->ppid = ppid;
    id->createTime = created;
    id->name = baseName(name);
    id->path = name.find(L'\\') == std::wstring::npos ? L"C:\\Programs\\" + name : name;
    id->user = L"someone";
    ProcRow r;
    r.id = id;
    return r;
}

Snapshot sample(u64 time, std::vector<ProcRow> procs, std::vector<ProcRow> exited = {}) {
    Snapshot s;
    s.time = time;
    s.procs = std::move(procs);
    s.exited = std::move(exited);
    return s;
}

// The record of the process with this id that started last, or at exactly `start`.
const ProcRecord* newestRecord(const std::vector<ProcRecord>& all, u32 pid, u64 start = 0) {
    const ProcRecord* newest = nullptr;
    for (const ProcRecord& r : all)
        if (r.pid == pid && (!start || r.start == start) && (!newest || r.start >= newest->start)) newest = &r;
    return newest;
}

std::vector<ProcRecord> recordsOf(const ProcessHistory& h) {
    std::vector<ProcRecord> all;
    for (const ProcessHistory::Shared& r : h.snapshotRecords())
        all.push_back(*r);
    return all;
}

// A recorder that knows of no process, account, task or startup entry but the ones it is told about.
ProcessHistory::Config quiet(const std::wstring& dir = {}) {
    ProcessHistory::Config c;
    c.dir = dir;
    c.keepOnDisk = !dir.empty();
    c.checkFiles = false;
    c.sources.process = [](u32, ProcessHistory::Alive&) {
        return false;
    };
    c.sources.account = [](const std::wstring& sid) {
        return L"TEST\\" + sid;
    };
    c.sources.startupEntries = [] {
        return std::vector<StartupItem>();
    };
    c.sources.scheduledTasks = [] {
        return std::vector<StartupItem>();
    };
    return c;
}

// ================================================================ what started it
void testOrigins() {
    using Source = StartupItem::Source;
    const std::vector<std::wstring> schedule{L"Schedule"}, dcom{L"DcomLaunch", L"BrokerInfrastructure"},
        appinfo{L"Appinfo"}, spooler{L"Spooler"};
    const std::vector<StartupItem> tasks{item(Source::ScheduledTask, L"Nightly", L"C:\\Programs\\cmd.exe",
                                              L"C:\\Programs\\cmd.exe /c nightly.cmd", L"\\Vendor"),
                                         item(Source::ScheduledTask, L"Hourly", L"C:\\Programs\\cmd.exe",
                                              L"C:\\Programs\\cmd.exe /c hourly.cmd", L"\\Vendor"),
                                         item(Source::ScheduledTask, L"Updater", L"C:\\Programs\\update.exe",
                                              L"\"C:\\Programs\\update.exe\" --check", L"\\")};
    const std::vector<StartupItem> startup{item(Source::RegistryRun, L"Chat", L"C:\\Programs\\chat.exe",
                                                L"\"C:\\Programs\\chat.exe\" --minimized", L"HKCU\\...\\Run")};
    const ProcRecord manager = rec(700, inWindows(L"System32\\services.exe"));
    const std::wstring svchost = inWindows(L"System32\\svchost.exe");

    {   // a service
        const ProcRecord r = rec(800, L"spoolsv.exe", L"", 700);
        OriginFacts f;
        f.parent = &manager;
        f.ownServices = &spooler;
        const ProcOrigin o = describeOrigin(r, f);
        expect(o.kind == OriginKind::Service && o.name == L"Spooler",
               L"a child of the service manager is named as its service", o.detail);
        expect(originLabel(o) == L"Service: Spooler" && originLabel(ProcOrigin{}) == L"Unknown",
               L"in a column that is one short text", originLabel(o));
        expect(o.target == OriginEntry{OriginEntry::Kind::Service, L"", L"Spooler"} &&
                   o.entryText() == L"service|Spooler",
               L"that service is the entry behind it", o.entryText());
    }
    {   // a service known only from its command line
        const ProcRecord r = rec(801, svchost, svchost + L" -k netsvcs -p -s Themes", 700);
        OriginFacts f;
        f.parent = &manager;
        const ProcOrigin o = describeOrigin(r, f);
        expect(o.kind == OriginKind::Service && o.name == L"Themes",
               L"a service host is named from its command line when the service list is not in yet", o.detail);
        expect(o.target.empty(), L"but what a command line says is no entry to switch off");
        const ProcRecord agent = rec(802, L"agent.exe", L"C:\\Programs\\agent.exe -k x -s Spooler", 700);
        const ProcOrigin other = describeOrigin(agent, f);
        expect(other.kind == OriginKind::Service && other.name.empty(),
               L"\"-s <word>\" of a program that is not the service host names no service", other.detail);
    }
    {   // programs that only call themselves something
        const ProcRecord fake = rec(700, L"services.exe"),
                         child = rec(803, L"x.exe", L"x.exe -k netsvcs -s WSearch", 700);
        OriginFacts f;
        f.parent = &fake;
        const ProcOrigin o = describeOrigin(child, f);
        expect(o.kind == OriginKind::Parent && o.target.empty(),
               L"a program named services.exe in another place is an ordinary parent", o.detail);
        ProcRecord medium = manager;
        medium.integrity = Integrity::Medium;
        f.parent = &medium;
        expect(describeOrigin(child, f).kind == OriginKind::Parent,
               L"Windows' own services.exe, started by a user, is an ordinary parent too");
        ProcRecord guessed = manager;
        guessed.pathGuessed = true;
        f.parent = &guessed;
        expect(describeOrigin(child, f).kind == OriginKind::Parent,
               L"a path read off a command line does not make a service manager");
        const ProcRecord explorer = rec(810, L"explorer.exe"), wmi = rec(811, L"WmiPrvSE.exe"),
                         task = rec(812, L"taskhostw.exe"), logon = rec(813, L"winlogon.exe");
        bool ordinary = true;
        for (const ProcRecord* p : {&explorer, &wmi, &task, &logon}) {
            f.parent = p;
            ordinary = ordinary && describeOrigin(child, f).kind == OriginKind::Parent;
        }
        expect(ordinary,
               L"nor do the names of the shell, WMI, the task host or the sign-in program elsewhere mean anything");
    }
    {   // scheduled tasks: two tasks run the same program, the arguments decide
        const ProcRecord parent = rec(900, svchost),
                         r = rec(901, L"cmd.exe", L"C:\\Programs\\cmd.exe /c hourly.cmd", 900);
        OriginFacts f;
        f.parent = &parent;
        f.parentServices = &schedule;
        f.tasks = &tasks;
        const ProcOrigin o = describeOrigin(r, f);
        expect(o.kind == OriginKind::ScheduledTask && o.name == L"\\Vendor\\Hourly",
               L"a child of the Task Scheduler is named as its task, by program and arguments", o.detail);
        expect(o.entryText() == L"task|\\Vendor|Hourly" && o.others == 1,
               L"with the entry, and how many others run the same program", o.entryText());
        const ProcRecord other = rec(902, L"other.exe", L"other.exe", 900);
        const ProcOrigin none = describeOrigin(other, f);
        expect(none.kind == OriginKind::ScheduledTask && none.name.empty() && none.target.empty(),
               L"a task that is no longer registered is still reported as started by the Task Scheduler", none.detail);
        const ProcRecord rootTask = rec(903, L"update.exe", L"\"C:\\Programs\\update.exe\" --check", 900);
        expect(describeOrigin(rootTask, f).name == L"\\Updater",
               L"a task in the root folder is named without a doubled backslash");
    }
    {   // WMI
        const ProcRecord parent = rec(1000, inWindows(L"System32\\wbem\\WmiPrvSE.exe")),
                         r = rec(1001, L"calc.exe", L"calc.exe", 1000);
        OriginFacts f;
        f.parent = &parent;
        expect(describeOrigin(r, f).kind == OriginKind::Wmi,
               L"a child of the WMI provider host is reported as started through WMI");
    }
    {   // COM and packaged apps
        const ProcRecord parent = rec(1100, svchost),
                         server = rec(1101, L"server.exe", L"C:\\Programs\\server.exe -Embedding", 1100);
        OriginFacts f;
        f.parent = &parent;
        f.parentServices = &dcom;
        expect(describeOrigin(server, f).kind == OriginKind::ComServer,
               L"a child of the COM launcher is reported as a COM server");
        const ProcRecord app =
            rec(1102, L"Calculator.exe", L"\"C:\\Programs\\Calculator.exe\" -ServerName:App.AppXabc.mca", 1100);
        const ProcOrigin o = describeOrigin(app, f);
        expect(o.kind == OriginKind::PackagedApp && o.name == L"App.AppXabc.mca",
               L"an activated packaged app is named by its application id", o.detail);
    }
    {   // the shell and startup entries
        const ProcRecord parent = rec(1200, inWindows(L"explorer.exe")),
                         chat = rec(1201, L"chat.exe", L"\"C:\\Programs\\chat.exe\" --minimized", 1200);
        OriginFacts f;
        f.parent = &parent;
        f.startup = &startup;
        const ProcOrigin o = describeOrigin(chat, f);
        expect(o.kind == OriginKind::StartupEntry && o.name == L"Chat",
               L"a child of Explorer that a startup entry runs is named as that entry", o.detail);
        expect(o.entryText() == L"startup|HKCU\\...\\Run|Chat", L"and that is the entry behind it", o.entryText());
        const ProcRecord notepad = rec(1202, L"notepad.exe", L"notepad.exe", 1200);
        expect(describeOrigin(notepad, f).kind == OriginKind::Shell,
               L"any other child of Explorer is reported as started from the shell");
    }
    {   // the recorded parent is not the creator
        const ProcRecord parent = rec(1300, L"setup.exe");
        ProcRecord r = rec(1301, L"installer.exe", L"installer.exe", 1300);
        r.creatorPid = 1400;
        r.creatorName = L"svchost.exe";
        OriginFacts f;
        f.parent = &parent;
        f.creatorServices = &appinfo;
        const ProcOrigin o = describeOrigin(r, f);
        expect(o.kind == OriginKind::Elevation,
               L"a process made by the elevation service for another program is reported as elevated");
        expect(containsI(o.detail, L"setup.exe") && containsI(o.detail, L"User Account Control"), L"naming who asked",
               o.detail);
        f.creatorServices = nullptr;
        const ProcOrigin spoofed = describeOrigin(r, f);
        expect(spoofed.kind == OriginKind::Parent && containsI(spoofed.detail, L"not the process that created it"),
               L"a parent that is not the creator is flagged", spoofed.detail);
    }
    {   // ordinary parents, and none
        const ProcRecord parent = rec(1500, L"cmd.exe", L"cmd.exe /c build.cmd"),
                         r = rec(1501, L"cl.exe", L"cl.exe a.cpp", 1500);
        OriginFacts f;
        f.parent = &parent;
        const ProcOrigin o = describeOrigin(r, f);
        expect(o.kind == OriginKind::Parent && o.name == L"cmd.exe" && containsI(o.detail, L"build.cmd"),
               L"an ordinary parent is named, with what a script host was running", o.detail);
        const ProcRecord orphan = rec(1502, L"lonely.exe", L"lonely.exe", 77);
        const ProcOrigin unknown = describeOrigin(orphan, OriginFacts{});
        expect(unknown.kind == OriginKind::Unknown && unknown.described,
               L"with no record of the parent the origin is reported as unknown, not guessed", unknown.detail);
        const ProcRecord logon = rec(1600, inWindows(L"System32\\winlogon.exe")),
                         init = rec(1601, L"userinit.exe", L"userinit.exe", 1600);
        f.parent = &logon;
        expect(describeOrigin(init, f).kind == OriginKind::SignIn,
               L"a child of the sign-in process is reported as part of signing in");
    }
}

void testCommandLines() {
    const struct {
        const wchar_t *line, *program;
    } programs[] = {
        {L"\"C:\\Program Files\\App\\app.exe\" --run", L"C:\\Program Files\\App\\app.exe"},
        {L"C:\\Program Files\\App\\app.exe --run", L"C:\\Program Files\\App\\app.exe"},
        {L"C:\\apps\\my.exercise\\run.exe x", L"C:\\apps\\my.exercise\\run.exe"},
        {L"C:\\a.exe.d\\b.exe", L"C:\\a.exe.d\\b.exe"},
        {L"C:\\tools\\old.com /x", L"C:\\tools\\old.com"},
        {L"C:\\Windows\\system32\\cmd /c C:\\tools\\x.exe", L""},   // where the program ends cannot be told
        {L"C:\\tools\\run /c x.exe", L""},
        {L"C:\\tools\\run -c x.exe", L""},
        {L"notepad.exe a.txt", L""},
        {L"\"C:\\unfinished.exe", L""},
        {L"\"\"", L""},
        {L"\"", L""},
        {L"C:", L""},
        {L"C:\\", L""},
        {L"\\\\server\\share\\x.exe", L""},
        {L"   ", L""},
        {L"", L""},
    };
    for (const auto& p : programs) {
        const std::wstring found = hist::programFromCommandLine(p.line);
        expect(found == p.program, L"the program of a command line", std::wstring(p.line) + L" -> " + found);
    }

    const std::wstring id = L"{AB8902B4-09CA-4BB6-B78D-A8F59079A8D5}";
    expect(hist::comAppId(L"C:\\Windows\\system32\\DllHost.exe /Processid:" + id) == id,
           L"the application id of a COM host");
    for (const wchar_t* bad : {L"dllhost.exe /Processid:{AB8902B4-09CA-4BB6-B78D-A8F59079A8D5}\\Other",
                               L"dllhost.exe /Processid:..\\..\\Run", L"dllhost.exe /Processid:", L"dllhost.exe",
                               L"dllhost.exe /Processid:{AB8902B4-09CA-4BB6-B78D-A8F59079A8DX}",
                               L"dllhost.exe /Processid:AB8902B4-09CA-4BB6-B78D-A8F59079A8D5"})
        expect(hist::comAppId(bad).empty(), L"anything else that follows /Processid: is not taken for one", bad);
}

// ================================================================ the entry behind an origin
void testEntries() {
    using Kind = OriginEntry::Kind;
    ProcOrigin service, needed, task;
    ProcOrigin rootTask, startup, none;
    service.target = {Kind::Service, L"", L"Spooler"};
    needed.target = {Kind::Service, L"", L"RpcSs"};
    task.target = {Kind::Task, L"\\Vendor", L"Nightly check"};
    rootTask.target = {Kind::Task, L"\\", L"Updater"};
    startup.target = {Kind::Startup, L"HKCU\\...\\Run", L"Chat | beta"};
    expect(originEntryText(service) == L"the service Spooler", L"a service is named");
    expect(originEntryText(task) == L"the scheduled task \\Vendor\\Nightly check", L"a task is named with its folder",
           originEntryText(task));
    expect(originEntryText(rootTask) == L"the scheduled task \\Updater", L"also in the root folder",
           originEntryText(rootTask));
    expect(originEntryText(startup) == L"the startup entry Chat | beta (HKCU\\...\\Run)",
           L"a startup entry is named with its place", originEntryText(startup));
    expect(originEntryText(none).empty(), L"an origin without an entry names nothing");
    expect(originEntryRefusal(service).empty() && originEntryRefusal(task).empty(),
           L"an ordinary service or task may be switched off");
    expect(!originEntryRefusal(needed).empty(), L"a service Windows cannot run without is refused",
           originEntryRefusal(needed));

    // Only decided here: decideDisable changes nothing.
    using Source = StartupItem::Source;
    const std::wstring svchost = inWindows(L"System32\\svchost.exe");
    RegisteredEntries now;
    now.services.resize(4);
    now.services[0].name = L"Agent";
    now.services[0].binaryPath = L"\"C:\\Programs\\agent.exe\" --service";
    now.services[0].pid = 5000;
    now.services[1].name = L"Themes";
    now.services[1].binaryPath = L"%SystemRoot%\\System32\\svchost.exe -k netsvcs -p";
    now.services[2].name = L"WSearch";
    now.services[2].binaryPath = L"\\SystemRoot\\system32\\SearchIndexer.exe /Embedding";
    now.services[3].name = L"RpcSs";
    now.services[3].binaryPath = L"C:\\Programs\\agent.exe";
    now.tasks = {item(Source::ScheduledTask, L"Nightly", L"C:\\Programs\\cmd.exe",
                      L"C:\\Programs\\cmd.exe /c nightly.cmd", L"\\Vendor"),
                 item(Source::ScheduledTask, L"Hourly", L"C:\\Programs\\cmd.exe",
                      L"C:\\Programs\\cmd.exe /c hourly.cmd", L"\\Vendor")};
    now.startup = {item(Source::RegistryRun, L"Chat", L"C:\\Programs\\chat.exe", L"C:\\Programs\\chat.exe --minimized",
                        L"HKCU\\...\\Run"),
                   item(Source::RegistryRunOnce, L"Once", L"C:\\Programs\\once.exe", L"C:\\Programs\\once.exe",
                        L"HKCU\\...\\RunOnce")};
    now.startup[1].canToggle = false;
    auto decide = [&](Kind kind, const wchar_t* where, const wchar_t* name, const std::wstring& path,
                      const std::wstring& cmd) {
        ProcRecord r = rec(4999, path, cmd);
        r.origin.target = {kind, where, name};
        return decideDisable(r, now);
    };
    const EntryDecision agent =
        decide(Kind::Service, L"", L"agent", L"C:\\Programs\\agent.exe", L"\"C:\\Programs\\agent.exe\" --service");
    expect(agent.verdict == EntryVerdict::Allowed && agent.service == &now.services[0],
           L"a service that is configured to run this very command line is confirmed");
    const EntryDecision themes = decide(Kind::Service, L"", L"Themes", svchost, svchost + L" -k netsvcs -p -s Themes");
    expect(themes.verdict == EntryVerdict::Allowed && themes.service == &now.services[1],
           L"so is one in a shared host that was given a process of its own", themes.message);
    expect(decide(Kind::Service, L"", L"WSearch", L"C:\\Programs\\evil.exe", L"evil.exe -s WSearch").verdict ==
               EntryVerdict::NotConfirmed,
           L"a record that blames a service that runs another program is not believed",
           decide(Kind::Service, L"", L"WSearch", L"C:\\Programs\\evil.exe", L"").message);
    expect(decide(Kind::Service, L"", L"Agent", L"C:\\Programs\\agent.exe", L"agent.exe").verdict ==
               EntryVerdict::NotConfirmed,
           L"nor is one whose command line is another");
    expect(decide(Kind::Service, L"", L"Gone", L"C:\\Programs\\agent.exe", L"").verdict == EntryVerdict::Gone,
           L"a service that is not registered (any more) is not there to switch off");
    expect(decide(Kind::Service, L"", L"RpcSs", L"C:\\Programs\\agent.exe", L"C:\\Programs\\agent.exe").verdict ==
               EntryVerdict::NeededByWindows,
           L"a service Windows needs is refused before anything else");
    ProcRecord hosted = rec(5000, L"agent.exe", L"");
    hosted.origin.target = {Kind::Service, L"", L"Agent"};
    expect(decideDisable(hosted, now).verdict == EntryVerdict::NotConfirmed,
           L"the process id the service has now proves nothing about a process that has gone");
    now.stillRunning = true;
    expect(decideDisable(hosted, now).verdict == EntryVerdict::Allowed, L"but it does while that very process runs");
    now.stillRunning = false;

    const EntryDecision hourly =
        decide(Kind::Task, L"\\Vendor", L"Hourly", L"C:\\Programs\\cmd.exe", L"C:\\Programs\\cmd.exe /c hourly.cmd");
    expect(hourly.verdict == EntryVerdict::Allowed && hourly.item == &now.tasks[1],
           L"a task that runs this program with these arguments is confirmed");
    expect(decide(Kind::Task, L"\\Vendor", L"Nightly", L"C:\\Programs\\cmd.exe", L"C:\\Programs\\cmd.exe /c hourly.cmd")
                   .verdict == EntryVerdict::NotConfirmed,
           L"its neighbour, which another command line fits, is not");
    expect(decide(Kind::Task, L"\\Microsoft\\Windows\\Defender", L"Scan", L"C:\\Programs\\cmd.exe", L"").verdict ==
               EntryVerdict::Gone,
           L"a task that does not exist is not there to switch off");
    expect(decide(Kind::Startup, L"HKCU\\...\\Run", L"Chat", L"C:\\Programs\\chat.exe", L"").verdict ==
               EntryVerdict::Allowed,
           L"a startup entry that runs this program is confirmed");
    expect(decide(Kind::Startup, L"HKCU\\...\\Run", L"Chat", L"C:\\Programs\\other.exe", L"").verdict ==
               EntryVerdict::NotConfirmed,
           L"one that runs another is not");
    expect(decide(Kind::Startup, L"HKCU\\...\\RunOnce", L"Once", L"C:\\Programs\\once.exe", L"").verdict ==
               EntryVerdict::NotSwitchable,
           L"one that Windows cannot switch off is left alone");
    expect(decide(Kind::None, L"", L"", L"C:\\Programs\\chat.exe", L"").verdict == EntryVerdict::NoEntry,
           L"no entry: nothing to do");
    expect(decide(Kind::Service, L"", L"a\\b", L"C:\\Programs\\agent.exe", L"").verdict == EntryVerdict::NoEntry,
           L"a name that no service can have is no entry");
    ProcRecord guessed = rec(4999, L"chat.exe");
    guessed.pathGuessed = true;
    guessed.origin.target = {Kind::Startup, L"HKCU\\...\\Run", L"Chat"};
    expect(decideDisable(guessed, now).verdict == EntryVerdict::NotConfirmed,
           L"a path that was only read off a command line confirms nothing");
}

// ================================================================ the lines of the files
constexpr u64 kPiece = hist::pieceKey(20261230, 1);

struct ReadBack {
    std::vector<ProcRecord> records;
    u64 rejected = 0;
    bool refused = false;
};
ReadBack readLines(const std::vector<std::string>& lines, size_t most = 0, const std::string& header = "V\t1") {
    hist::Reader reader(most);
    reader.beginFile(kPiece);
    reader.line(header);
    for (const std::string& line : lines)
        reader.line(std::string_view(line).substr(0, line.find('\n')));
    ReadBack out;
    out.refused = reader.fileRefused();
    out.rejected = reader.rejected();
    reader.finish(out.records, nullptr);
    return out;
}

ProcRecord fullRecord() {
    ProcRecord r =
        recorded(4242, timeOf(2026, 12, 30), L"tool.exe", L"\"C:\\Programs\\tool.exe\" a\tb \\ c\r\nd \u00e9\u4e2d");
    r.ppid = 17;
    r.parentStart = r.start - 5 * kSecond;
    r.parentId = recordId(r.parentStart, r.ppid);
    r.creatorPid = 99;
    r.creatorName = L"maker.exe";
    r.session = 2;
    r.exact = r.fromBoot = r.startFromEvent = true;
    r.integrity = Integrity::High;
    r.user = L"DOMAIN\\someone";
    r.endKind = EndKind::Exact;
    r.end = r.start + 3 * kSecond;
    r.hasExitCode = true;
    r.exitCode = 0xC0000005;
    r.sign = SignState::Valid;
    r.signer = L"Example Corp";
    r.sha256 = std::wstring(64, L'a');
    r.fileChanged = true;
    r.origin.described = true;
    r.origin.kind = OriginKind::ScheduledTask;
    r.origin.name = L"\\Vendor\\Check";
    r.origin.target = {OriginEntry::Kind::Task, L"\\Vendor", L"Check"};
    r.origin.others = 2;
    r.origin.parentName = L"svchost.exe";
    r.origin.parentCommand = L"svchost.exe -k netsvcs";
    return r;
}

std::vector<std::string> linesOf(const ProcRecord& r) {
    std::vector<std::string> out;
    const std::string all = hist::allLines(r);
    for (size_t at = 0; at < all.size();) {
        const size_t nl = all.find('\n', at);
        out.push_back(all.substr(at, nl - at));
        at = nl + 1;
    }
    return out;
}

std::string replaced(const std::string& line, size_t field, const std::string& with) {
    size_t at = 0;
    for (size_t i = 0; i < field; ++i)
        at = line.find('\t', at) + 1;
    const size_t end = line.find('\t', at);
    return line.substr(0, at) + with + (end == std::string::npos ? std::string() : line.substr(end));
}

// What must hold for a record whatever the file said.
bool sane(const ProcRecord& r) {
    const bool hash = r.sha256.empty() ||
                      (r.sha256.size() == 64 && r.sha256.find_first_not_of(L"0123456789abcdef") == std::wstring::npos);
    const bool end = r.endKind == EndKind::Running || r.endKind == EndKind::NotSeen ? r.end == 0 : r.end >= r.start;
    return r.id == recordId(r.start, r.pid) && r.pid && r.start && hash && end &&
           r.commandLine.size() <= hist::kCommandLineChars && r.path.size() <= hist::kPathChars &&
           r.name.size() <= hist::kNameChars && r.commandLine.find(L'\0') == std::wstring::npos &&
           (size_t)r.origin.kind < (size_t)OriginKind::Count && wellFormed(r.origin.target) &&
           (!r.parentId || r.parentId == recordId(r.parentStart, r.ppid)) && r.lifetime(r.start).value_or(0) >= 0;
}

void testLines() {
    const ProcRecord full = fullRecord();
    const std::vector<std::string> lines = linesOf(full);
    expect(lines.size() == 4 && lines[0][0] == 'S' && lines[1][0] == 'O' && lines[2][0] == 'F' && lines[3][0] == 'E',
           L"a complete record takes four lines");
    const ReadBack back = readLines(lines);
    if (expect(back.records.size() == 1 && !back.rejected, L"which are read back as one record")) {
        const ProcRecord& r = back.records[0];
        expect(r.id == full.id && r.pid == full.pid && r.ppid == 17 && r.start == full.start &&
                   r.parentStart == full.parentStart && r.parentId == full.parentId,
               L"with its identity and its parent's");
        expect(r.commandLine == full.commandLine,
               L"a command line with tabs, backslashes, line breaks and other scripts survives", r.commandLine);
        expect(r.exact && r.fromBoot && r.startFromEvent && !r.pathGuessed && r.integrity == Integrity::High &&
                   r.session == 2 && r.user == full.user,
               L"how it was seen, and as whom it ran");
        expect(r.creatorPid == 99 && r.creatorName == L"maker.exe", L"who created it");
        expect(r.endKind == EndKind::Exact && r.end == full.end && r.hasExitCode && r.exitCode == 0xC0000005,
               L"its end and exit code");
        expect(r.sign == SignState::Valid && r.signer == full.signer && r.sha256 == full.sha256 && r.fileChanged,
               L"its program file");
        expect(sameFacts(r.origin, full.origin) && r.origin.detail == originSentence(full) && !r.origin.detail.empty(),
               L"its origin, with the sentence made anew", r.origin.detail);
    }

    // Any order: what is said before the start is kept until that comes.
    std::vector<std::string> backwards(lines.rbegin(), lines.rend());
    const ReadBack late = readLines(backwards);
    expect(late.records.size() == 1 && late.records[0].endKind == EndKind::Exact &&
               late.records[0].sha256 == full.sha256 && late.records[0].origin.kind == OriginKind::ScheduledTask,
           L"lines that come before the start line count as well");
    expect(readLines({lines[1], lines[2], lines[3]}).records.empty(), L"without a start line there is no record");

    // A second, poorer account of the same process takes nothing away.
    ProcRecord poor = recorded(full.pid, full.start, L"tool.exe");
    poor.origin.described = true;
    std::vector<std::string> again = lines;
    for (const std::string& line : linesOf(poor))
        again.push_back(line);
    ProcRecord about = full;
    about.endKind = EndKind::Approximate;
    about.end = full.start + 9 * kSecond;
    again.push_back(hist::endLine(about));
    const ReadBack merged = readLines(again);
    expect(merged.records.size() == 1 && merged.records[0].exact && merged.records[0].commandLine == full.commandLine &&
               merged.records[0].origin.kind == OriginKind::ScheduledTask && merged.records[0].end == full.end,
           L"a later line that knows less does not replace what is known");
    ProcRecord news;
    ProcRecord fuller = poor;
    hist::mergeFacts(fuller, full);
    expect(hist::newFacts(poor, fuller, news) && !hist::newFacts(fuller, fuller, news),
           L"what became known later is told apart from what was known");
    hist::newFacts(poor, fuller, news);
    const ReadBack added = readLines({linesOf(poor)[0], hist::laterLine(news)});
    expect(added.records.size() == 1 && added.records[0].commandLine == full.commandLine &&
               added.records[0].parentId == full.parentId && added.records[0].user == full.user,
           L"and a line of its own adds it to the record");
}

void testHostileLines() {
    const std::vector<std::string> good = linesOf(fullRecord());
    const std::string start = good[0], origin = good[1], file = good[2], end = good[3];

    const struct {
        const wchar_t* what;
        std::string line;
    } dropped[] = {
        {L"an empty line", ""},
        {L"a line without fields", "S"},
        {L"a kind of line that does not exist", "X\t1\t2"},
        {L"a kind of more than one letter", "SS" + start.substr(1)},
        {L"a second version line", "V\t1"},
        {L"a start line with a field missing", start.substr(0, start.rfind('\t'))},
        {L"a start line with a field too many", start + "\tmore"},
        {L"a thousand empty fields", "S" + std::string(1000, '\t')},
        {L"a process id that is no number", replaced(start, 2, "42x")},
        {L"a negative process id", replaced(start, 2, "-5")},
        {L"a process id with a sign", replaced(start, 2, "+4242")},
        {L"a process id with blanks", replaced(start, 2, " 4242")},
        {L"an empty process id", replaced(start, 2, "")},
        {L"a process id beyond 32 bits", replaced(start, 2, "4294971538")},
        {L"process id 0", replaced(start, 2, "0")},
        {L"a start beyond 64 bits", replaced(start, 4, "99999999999999999999999999")},
        {L"start 0", replaced(start, 4, "0")},
        {L"an id that is not made from start and process id", replaced(start, 1, "deadbeef")},
        {L"an empty id", replaced(start, 1, "")},
        {L"flags that do not exist", replaced(start, 8, "255")},
        {L"an integrity level that does not exist", replaced(start, 9, "godlike")},
        {L"an integrity level given as a number", replaced(start, 9, "3")},
        {L"an unknown escape", replaced(start, 12, "a\\x")},
        {L"a backslash at the end of a field", replaced(start, 12, "a\\")},
        {L"a NUL character", replaced(start, 12, std::string("a\0b", 3))},
        {L"bytes that are not UTF-8", replaced(start, 12, "\xC3\x28\xFF")},
        {L"a command line longer than any we write",
         replaced(start, 12, std::string(hist::kCommandLineChars + 1, 'a'))},
        {L"an origin that does not exist", replaced(origin, 2, "magic")},
        {L"a service name with a path in it",
         replaced(replaced(replaced(origin, 4, "service"), 5, ""), 6, "..\\\\..\\\\x")},
        {L"a task without a folder", replaced(origin, 5, "")},
        {L"a kind of entry that does not exist", replaced(origin, 4, "driver")},
        {L"a name without a kind of entry", replaced(replaced(origin, 4, "none"), 5, "")},
        {L"a state of the signature that does not exist", replaced(file, 2, "trusted")},
        {L"a hash that is too short", replaced(file, 4, std::string(63, 'a'))},
        {L"a hash with other characters", replaced(file, 4, std::string(63, 'a') + "g")},
        {L"an end of a kind that does not exist", replaced(end, 3, "maybe")},
        {L"an exact end without a time", replaced(end, 2, "0")},
        {L"a time for an end nobody saw", replaced(end, 3, "unseen")},
        {L"an exit code beyond 32 bits", replaced(end, 4, "4294967296")},
    };
    // Each on its own, before a good record of another process: it is dropped and counted, and the
    // record behind it is read all the same.
    const ProcRecord other = recorded(777, timeOf(2026, 12, 29), L"other.exe");
    for (const auto& d : dropped) {
        const ReadBack r = readLines({d.line, linesOf(other)[0]});
        expect(r.records.size() == 1 && r.records[0].pid == 777 && r.rejected == 1, d.what,
               counted(r.records.size(), L"records") + format(L", %llu rejected", r.rejected));
    }

    // Times that cannot be: taken for what they are worth.
    const ReadBack early = readLines({start, replaced(end, 2, "5")});
    expect(early.records.size() == 1 && sane(early.records[0]) && early.records[0].lifetime(0) == 0.0,
           L"an end before the start gives a life of 0 seconds, not of centuries");
    const ReadBack child = readLines({replaced(start, 5, std::to_string(timeOf(2027, 6, 1)))});
    expect(child.records.size() == 1 && !child.records[0].parentId,
           L"a parent that started long after its child is not linked");

    // Cut short anywhere, and with single bits turned over: nothing breaks, and what is accepted makes sense.
    std::string all;
    for (const std::string& line : good)
        all += line + "\n";
    size_t insane = 0;
    for (const std::string& line : good)
        for (size_t cut = 0; cut <= line.size(); ++cut)
            for (const ProcRecord& r : readLines({start, line.substr(0, cut)}).records)
                insane += !sane(r);
    expect(insane == 0, L"lines cut short at every place leave only records that make sense",
           counted(insane, L"that do not"));
    u32 random = 2463534242u;
    const auto next = [&] {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        return random;
    };
    size_t accepted = 0;
    for (int round = 0; round < 3000; ++round) {
        std::string bytes = all;
        for (u32 flips = 1 + next() % 4; flips; --flips)
            bytes[next() % bytes.size()] ^= (char)(1 << next() % 8);
        std::vector<std::string> damaged;
        for (size_t at = 0; at < bytes.size();) {
            const size_t nl = std::min(bytes.find('\n', at), bytes.size());
            damaged.push_back(bytes.substr(at, nl - at));
            at = nl + 1;
        }
        for (const ProcRecord& r : readLines(damaged).records) {
            ++accepted;
            insane += !sane(r);
        }
    }
    expect(insane == 0, L"nor do bits turned over make one that does not", counted(accepted, L"records accepted"));

    for (const char* header : {"", "V", "V\t2", "V\t1\t", "S\t1", "\xEF\xBB\xBFV\t1"}) {
        const ReadBack r = readLines(good, 0, header);
        expect(r.records.empty() && r.refused, L"a file that does not begin with this version's line is not read",
               widen(header));
    }
}

// Several processes had the same id, and nobody saw them end; and more records than are wanted.
void testReaderLimits() {
    const u64 t0 = timeOf(2026, 12, 1);
    const ReadBack same =
        readLines({linesOf(recorded(620, t0, L"a.exe"))[0], linesOf(recorded(620, t0 + 2 * kDay, L"c.exe"))[0],
                   linesOf(recorded(620, t0 + kDay, L"b.exe"))[0]});
    expect(same.records.size() == 3 && same.records[0].endNotSeen() && same.records[1].endNotSeen() &&
               !same.records[2].isEnded(),
           L"of three processes with one id that nobody saw end, all but the last have ended");

    std::vector<std::string> lines;
    const ProcRecord service = recorded(1000, t0, L"service.exe");   // the oldest, and still running
    lines.push_back(linesOf(service)[0]);
    for (u32 i = 0; i < 3000; ++i) {
        ProcRecord r = recorded(2000 + i, t0 + (i + 1) * kSecond, L"short.exe");
        r.endKind = EndKind::Exact;
        r.end = r.start + kSecond;
        for (const std::string& line : linesOf(r))
            lines.push_back(line);
    }
    ProcRecord first = recorded(2000, t0 + kSecond, L"short.exe", L"told again");
    lines.push_back(linesOf(first)[0]);   // about a record that was let go long ago
    const ReadBack few = readLines(lines, 10);
    expect(few.records.size() == 11 && few.records[0].pid == 1000 && !few.records[0].isEnded(),
           L"with a limit, the newest that have ended stay, and everything that has not",
           counted(few.records.size(), L"records"));
    expect(!newestRecord(few.records, 2000) && newestRecord(few.records, 4999),
           L"one that was let go does not come back as running because a later line names it");
}

// ================================================================ the files
void testFileNames() {
    u64 key = 0;
    expect(hist::pieceName(hist::pieceKey(20261230, 1)) == L"processes-20261230.tsv", L"a file is named by its day");
    expect(hist::pieceName(hist::pieceKey(20261230, 12)) == L"processes-20261230-012.tsv",
           L"and by its number, from the second on");
    expect(hist::parsePieceName(L"processes-20261230.tsv", key) && key == hist::pieceKey(20261230, 1),
           L"the first of a day");
    expect(hist::parsePieceName(L"processes-20261230-012.tsv", key) && key == hist::pieceKey(20261230, 12),
           L"the twelfth");
    expect(hist::parsePieceName(L"processes-20261230-1234.tsv", key) && key == hist::pieceKey(20261230, 1234),
           L"and one of a very busy day");
    for (const wchar_t* name :
         {L"processes-old.tsv", L"processes-20261230 - Copy.tsv", L"processes-20261230-001.tsv",
          L"processes-20261230-12.tsv", L"processes-20261230-.tsv", L"processes-2026123.tsv", L"processes-20261330.tsv",
          L"processes-20261232.tsv", L"processes-20261230-0123456789012.tsv", L"processes-20261230.tsv.bak",
          L"xrocesses-20261230.tsv", L"processes-.tsv", L""})
        expect(!hist::parsePieceName(name, key), L"another name is not one of ours", name);
    expect(hist::dayOf(timeOf(2026, 12, 30, 23)) == 20261230 && hist::dayOf(timeOf(2027, 1, 1, 0)) == 20270101,
           L"the day of a time");
}

void testReadingFolders() {
    const HistoryFolder folder;
    const std::string good = hist::startLine(recorded(10, timeOf(2026, 12, 28), L"one.exe"));
    folder.write(L"processes-20261228.tsv", "V\t1\n" + good);
    folder.write(L"processes-20261229.tsv",
                 "V\t1\n" + std::string(300'000, 'x') + "\n" +
                     hist::startLine(recorded(11, timeOf(2026, 12, 29), L"two.exe")) +
                     hist::startLine(recorded(12, timeOf(2026, 12, 29), L"three.exe")).substr(0, 60));
    folder.write(L"processes-20261230.tsv",
                 "V\t9\n" + hist::startLine(recorded(13, timeOf(2026, 12, 30), L"future.exe")));
    folder.write(L"processes-20261230-002.tsv", good);   // no version line
    folder.write(L"processes-20261230-003.tsv", "");
    folder.write(L"processes-old.tsv", "V\t1\n" + hist::startLine(recorded(14, timeOf(2026, 12, 30), L"stray.exe")));
    std::vector<ProcRecord> all;
    const HistoryReadResult r = historyLoad(folder.path, all, 0);
    expect(all.size() == 2 && all[0].pid == 10 && all[1].pid == 11,
           L"the good lines of this version's files are read, and no others", counted(all.size(), L"records"));
    expect(r.files == 3 && r.filesSkipped == 2 && !r.problem.empty(), L"files in another form are counted and named",
           r.problem);
    expect(r.linesRejected == 1,
           L"a line longer than any of ours is dropped, and a last line that was never finished is not looked at",
           format(L"%llu rejected", r.linesRejected));
    std::atomic<bool> giveUp{true};
    historyLoad(folder.path, all, 0, &giveUp);
    expect(all.empty(), L"told to give up, it does");
    expect(historyLoad(folder.path + L"\\missing", all, 0).problem.empty() && all.empty() &&
               historyLoad(L"", all, 0).problem.empty(),
           L"no folder: no history, and no error");
}

void testWriter() {
    const u64 now = timeOf(2026, 12, 30);
    std::wstring told;
    {
        const HistoryFolder folder;
        hist::Writer first, second;
        expect(first.open(folder.path).empty() && first.isOpen(), L"one writer opens the folder");
        told = second.open(folder.path);
        expect(!told.empty() && second.busy() && !second.isOpen(), L"a second is refused, and told why", told);
        expect(!historyDelete(folder.path).empty(), L"and deleting the files is refused meanwhile",
               historyDelete(folder.path));
        std::string lines = hist::startLine(recorded(1, now, L"x.exe"));
        expect(!second.append(lines, {}, now).empty() && !lines.empty(), L"it writes nothing");
        expect(first.append(lines, {}, now).empty() && lines.empty() && folder.files(L"processes-*").size() == 1,
               L"the first does");
        first = {};
        expect(second.open(folder.path).empty() && !second.busy(),
               L"when the first has gone the second can have the folder");
        second = {};
        expect(historyDelete(folder.path).empty() && folder.files(L"*").empty(),
               L"and then the files can be deleted: none is left, nor the lock", joined(folder.files(L"*")));
        expect(historyDelete(folder.path + L"\\missing").empty(),
               L"where there is no folder there is nothing to delete");
    }
    const std::string line = hist::startLine(recorded(2, now, L"y.exe", std::wstring(1000, L'c')));
    {   // today's files count, too
        const HistoryFolder folder;
        hist::Writer w;
        w.open(folder.path);
        hist::Limits limits;
        limits.sweep = true;
        limits.maxBytes = 1u << 20;
        bool within = true, written = true;
        for (int i = 0; i < 60; ++i) {
            std::string lines;
            while (lines.size() < 100'000)
                lines += line;
            written = w.append(lines, limits, now).empty() && lines.empty() && written;
            within = within && folder.historyBytes() <= limits.maxBytes;
        }
        expect(written, L"six times the limit is written in one day");
        expect(within, L"and all files together never exceed it", format(L"%llu bytes", folder.historyBytes()));
        expect(folder.historyBytes() > limits.maxBytes / 2, L"nor is more thrown away than has to be",
               joined(folder.files(L"processes-*")));
        expect(w.deletedUpTo() > hist::pieceKey(20261230, 1) && w.current() > w.deletedUpTo(),
               L"the oldest went first");
        std::vector<ProcRecord> all;
        const HistoryReadResult r = historyLoad(folder.path, all, 0);
        expect(all.size() == 1 && !r.linesRejected && !r.filesSkipped, L"every file that is left is whole");
    }
    {   // a recorder that was not told to sweep
        const HistoryFolder folder;
        hist::Writer w;
        w.open(folder.path);
        hist::Limits limits;
        limits.keepDays = 1;
        limits.maxBytes = 1u << 20;
        folder.write(L"processes-20200101.tsv", "V\t1\n" + line);
        std::wstring problem;
        std::string lines;
        for (int i = 0; i < 30 && problem.empty(); ++i) {
            while (lines.size() < 100'000)
                lines += line;
            problem = w.append(lines, limits, now);
        }
        w.sweep(limits, now);
        expect(!problem.empty() && !lines.empty(),
               L"without leave to delete it stops writing at the limit, and says so", problem);
        expect(folder.historyBytes() <= limits.maxBytes && folder.files(L"processes-2020*").size() == 1,
               L"and deletes nothing, however old");
    }
    {   // how old, going by the name
        const HistoryFolder folder;
        for (const wchar_t* name : {L"processes-20261221.tsv", L"processes-20261222.tsv", L"processes-20261222-002.tsv",
                                    L"processes-20261223.tsv", L"processes-20261229.tsv", L"processes-old.tsv",
                                    L"processes-20261221 - Copy.tsv", L"notes.txt"})
            folder.write(name, "V\t1\n");
        hist::Writer w;
        w.open(folder.path);
        hist::Limits limits;
        limits.sweep = true;
        limits.keepDays = 7;
        w.sweep(limits, now);
        const std::wstring left = joined(folder.files(L"*.t*"));
        expect(left == L"notes.txt processes-20261221 - Copy.tsv processes-20261223.tsv processes-20261229.tsv "
                       L"processes-old.tsv",
               L"what is older than seven days goes; seven days old, and other people's files, stay", left);
        limits.keepDays = 0;
        w.sweep(limits, now + 400 * kDay);
        expect(folder.files(L"processes-2026122*").size() == 3, L"no number of days: none goes for its age");
    }
    {   // how much
        const HistoryFolder folder;
        for (const wchar_t* name : {L"processes-20261225.tsv", L"processes-20261226.tsv", L"processes-20261227.tsv",
                                    L"processes-20261228.tsv"})
            folder.write(name, std::string(400'000, 'x'));
        hist::Writer w;
        w.open(folder.path);
        hist::Limits limits;
        limits.sweep = true;
        limits.maxBytes = 1u << 20;
        w.sweep(limits, now);
        const std::wstring left = joined(folder.files(L"processes-*"));
        expect(left == L"processes-20261227.tsv processes-20261228.tsv",
               L"beyond the size limit the oldest go, and only as many as have to", left);
    }
    {   // a line that was never finished, and files in the way
        const HistoryFolder folder, elsewhere;
        folder.write(L"processes-20261230.tsv", "V\t1\n" + line + line.substr(0, 40));
        hist::Writer w;
        w.open(folder.path);
        std::string lines = hist::startLine(recorded(3, now, L"z.exe"));
        w.append(lines, {}, now);
        std::vector<ProcRecord> all;
        const HistoryReadResult r = historyLoad(folder.path, all, 0);
        expect(all.size() == 2 && r.linesRejected == 1, L"what follows an unfinished line is not lost with it",
               counted(all.size(), L"records"));

        elsewhere.write(L"precious.txt", "do not touch");
        const u64 tomorrow = now + kDay;
        if (CreateHardLinkW(folder.file(L"processes-20261231.tsv").c_str(), elsewhere.file(L"precious.txt").c_str(),
                            nullptr)) {
            lines = hist::startLine(recorded(4, tomorrow, L"w.exe"));
            const std::wstring problem = w.append(lines, {}, tomorrow);
            expect(problem.empty() && elsewhere.read(L"precious.txt") == "do not touch",
                   L"a file that is another file under a second name is not written to", problem);
            expect(folder.files(L"processes-20261231-002.tsv").size() == 1, L"the next one of the day is used instead");
        }
        folder.write(L"processes-20270101.tsv", "something else entirely");
        lines = hist::startLine(recorded(5, now + 2 * kDay, L"v.exe"));
        w.append(lines, {}, now + 2 * kDay);
        expect(folder.read(L"processes-20270101.tsv") == "something else entirely" &&
                   folder.files(L"processes-20270101-002.tsv").size() == 1,
               L"nor is one in another form");
    }
}

void testFolderProtection() {
    const struct {
        const wchar_t* what;
        const wchar_t* sddl;
        bool trusted;
    } folders[] = {
        {L"administrators and the system only", L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", true},
        {L"the same, owned by the system", L"O:SYG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", true},
        {L"users may read", L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)", true},
        {L"users are kept out by name", L"O:BAG:BAD:P(D;OICI;FA;;;BU)(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", true},
        {L"owned by the users", L"O:BUG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", false},
        {L"users may change files", L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)", false},
        {L"users may make files", L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;0x2;;;BU)", false},
        {L"users may make folders, as in ProgramData itself",
         L"O:SYG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;CI;0x116;;;BU)", false},
        {L"everybody may write", L"O:BAG:BAD:P(A;;GW;;;WD)", false},
        {L"whoever creates a file in it owns it", L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICIIO;GA;;;CO)",
         false},
        {L"users may change who may", L"O:BAG:BAD:P(A;OICI;FA;;;BA)(A;;WD;;;BU)", false},
        {L"no permissions at all, which means everybody", L"O:BAG:BAD:NO_ACCESS_CONTROL", false},
        {L"permissions are not given", L"O:BAG:BA", false},
    };
    for (const auto& f : folders) {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!expect(ConvertStringSecurityDescriptorToSecurityDescriptorW(f.sddl, SDDL_REVISION_1, &sd, nullptr) != 0,
                    L"a description of permissions", f.sddl))
            continue;
        const wchar_t* wrong = hist::notProtected(sd);
        LocalFree(sd);
        expect((wrong == nullptr) == f.trusted, f.what, wrong ? wrong : L"trusted");
    }
}

// ================================================================ the recorder
void testRecorder() {
    const HistoryFolder folder;
    const u64 t0 = nowFileTime() - 3600 * kSecond;   // an hour ago
    // Process ids no real process has (they are far above anything Windows hands out).
    const u32 A = 0x3FFF0010, B = 0x3FFF0020, C = 0x3FFF0030, D = 0x3FFF0040, E = 0x3FFF0050;
    const std::wstring oddLine = L"\"C:\\Programs\\launcher.exe\" --run\ttab and \\ backslash";
    {
        ProcessHistory h;
        h.start(quiet(folder.path), nullptr);
        h.onLife(life(Start, t0, A, 0, L"launcher.exe", oddLine));
        h.onLife(life(Start, t0 + 1 * kSecond, B, A, L"child.exe", L"child.exe one"));
        h.onLife(life(End, t0 + 2 * kSecond, B, A, L"child.exe", L"", 0, 7));
        h.onLife(life(End, t0 + 3 * kSecond, A, 0, L"launcher.exe", L"", 0, 0));
        // The launcher's id is given to another program; then something claims that id as its parent.
        h.onLife(life(Start, t0 + 100 * kSecond, A, 0, L"other.exe", L"other.exe"));
        h.onLife(life(Start, t0 + 101 * kSecond, C, A, L"grandchild.exe", L"grandchild.exe"));
        // A process whose recorded parent is not the one that made it.
        ProcLife assignedLife = life(Start, t0 + 102 * kSecond, D, C, L"assigned.exe", L"assigned.exe", A);
        assignedLife.userSid = L"S-1-5-21-1";
        h.onLife(assignedLife);
        // A process whose parent ended long before: nothing must link it to the dead one.
        h.onLife(life(Start, t0 + 200 * kSecond, E, B, L"late.exe", L"late.exe"));
        expect(h.flush(), L"what has arrived is recorded and written");
        const ProcessHistory::Status status = h.status();
        expect(status.saving && status.problem.empty() && !status.eventsLost && !status.linesLost &&
                   !status.itemsFailed,
               L"and nothing was lost on the way", status.problem);
        const std::vector<ProcRecord> all = recordsOf(h);
        expect(all.size() == 6, L"six starts are recorded", counted(all.size(), L"records"));
        const ProcRecord* first = newestRecord(all, A, t0);
        const ProcRecord* child = newestRecord(all, B);
        const ProcRecord* second = newestRecord(all, A, t0 + 100 * kSecond);
        const ProcRecord* grand = newestRecord(all, C);
        const ProcRecord* assigned = newestRecord(all, D);
        const ProcRecord* late = newestRecord(all, E);
        if (!expect(first && child && second && grand && assigned && late, L"each is found by its id and start time"))
            return;
        expect(child->endKind == EndKind::Exact && child->hasExitCode && child->exitCode == 7 &&
                   child->end == t0 + 2 * kSecond,
               L"an end carries the exact time and the exit code");
        expect(child->parentId == first->id && child->parentStart == t0,
               L"a child is linked to its parent, with the parent's start time");
        expect(first->path == L"C:\\Programs\\launcher.exe" && first->name == L"launcher.exe",
               L"the program is taken from the command line when the process cannot be asked", first->path);
        expect(first->pathGuessed && first->startFromEvent, L"and that is marked as a guess");
        expect(first->exact && first->isEnded() && !second->isEnded() && first->id != second->id,
               L"a reused id gives a new record; the old one keeps its own");
        expect(grand->parentId == second->id && grand->parentStart == t0 + 100 * kSecond,
               L"a child of the reused id is linked to the process that has it now, not to the one that had it");
        expect(assigned->creatorPid == A && assigned->creatorName == L"other.exe",
               L"a creator that is not the recorded parent is kept", assigned->creatorName);
        expect(containsI(assigned->origin.detail, L"not the process that created it"), L"and flagged",
               assigned->origin.detail);
        expect(assigned->user == L"TEST\\S-1-5-21-1", L"the account is named", assigned->user);
        expect(late->parentId == 0 && late->origin.kind == OriginKind::Unknown && late->origin.described,
               L"a parent that ended long before is not mistaken for the parent");
        const auto chain = h.ancestry(grand->id);
        expect(chain.size() == 2 && chain[0].rec.pid == C && chain[1].rec.pid == A &&
                   chain[1].rec.start == t0 + 100 * kSecond,
               L"the chain of ancestors follows the right incarnation of an id");
        const auto chain2 = h.ancestry(child->id);
        expect(chain2.size() == 2 && chain2[1].recorded && !chain2[1].goneBeforeChildEnded,
               L"an ancestor that outlived its child is not marked as gone");
        const ProcessHistory::Shared one = h.record(child->id);
        expect(one && one->pid == B && !h.record(12345), L"a record is found by its id");
        h.stop();
        expect(!h.flush() && !h.accepting(), L"after stop() nothing more is taken");
    }
    std::vector<ProcRecord> loaded;
    const HistoryReadResult read = historyLoad(folder.path, loaded, 0);
    expect(loaded.size() == 6 && !read.linesRejected && read.problem.empty(),
           L"what was recorded is read back from the files", counted(loaded.size(), L"records"));
    const ProcRecord* first = newestRecord(loaded, A, t0);
    const ProcRecord* child = newestRecord(loaded, B);
    expect(first && first->commandLine == oddLine, L"a command line with a tab and a backslash survives the round trip",
           first ? first->commandLine : L"");
    expect(child && child->isEnded() && child->exitCode == 7 && child->parentStart == t0 && first &&
               child->parentId == first->id,
           L"ends, exit codes and parent links are read back");
    const std::string bytes = folder.read(folder.files(L"processes-*").front());
    size_t starts = 0;
    for (size_t at = bytes.find("\nS\t"); at != std::string::npos; at = bytes.find("\nS\t", at + 1))
        ++starts;
    expect(starts == 6, L"every process is written down once, with its command line", counted(starts, L"start lines"));

    ProcessHistory h;   // a second run on the same files, then once more with the same object
    h.start(quiet(folder.path), nullptr);
    h.onSnapshot(sample(nowFileTime(), {}));
    h.flush();
    const std::vector<ProcRecord> now = recordsOf(h);
    const ProcRecord* second = newestRecord(now, A, t0 + 100 * kSecond);
    expect(second && second->endNotSeen() && !second->lifetime(nowFileTime()),
           L"a process the files left running and that is gone now is closed as 'ended, not seen when'");
    h.stop();
    h.start(quiet(folder.path), nullptr);
    expect(h.count() == 6, L"started again, the history holds every record once", counted(h.count(), L"records"));
    expect(h.clear().empty() && h.count() == 0 && folder.files(L"processes-*").empty(),
           L"clearing the history empties it and its files");
    h.stop();
}

// One process id, several processes.
void testReusedIds() {
    const u64 t0 = nowFileTime() - 1000 * kSecond;
    const u32 X = 0x3FFC0010, Y = 0x3FFC0020, Z = 0x3FFC0030, P = 0x3FFC0040;
    {
        ProcessHistory h;
        h.start(quiet(), nullptr);
        h.onSnapshot(sample(t0 + 1 * kSecond, {row(X, 0, t0, L"first.exe")}));
        // the id has a new owner by now
        h.onSnapshot(sample(t0 + 20 * kSecond, {row(X, 0, t0 + 10 * kSecond, L"second.exe")}));
        const std::vector<ProcRecord> before = recordsOf(h);
        const ProcRecord* noticed = newestRecord(before, X, t0);
        expect(noticed && noticed->endKind == EndKind::Approximate,
               L"a sample notices that the first process has gone");
        h.onLife(life(End, t0 + 5 * kSecond, X, 0, L"first.exe", L"", 0, 7));   // only now does its end arrive
        h.flush();
        const std::vector<ProcRecord> all = recordsOf(h);
        const ProcRecord* first = newestRecord(all, X, t0);
        const ProcRecord* second = newestRecord(all, X, t0 + 10 * kSecond);
        expect(first && first->endKind == EndKind::Exact && first->end == t0 + 5 * kSecond && first->hasExitCode &&
                   first->exitCode == 7,
               L"an end that arrives late goes to the process that ended");
        expect(second && !second->isEnded(), L"not to the one that has its id now");
        // A start that arrives late does not push out the process that has the id now.
        h.onLife(life(Start, t0 + 7 * kSecond, X, 0, L"between.exe", L"between.exe"));
        h.flush();
        h.onSnapshot(sample(t0 + 21 * kSecond, {row(X, 0, t0 + 10 * kSecond, L"second.exe")}));
        const std::vector<ProcRecord> later = recordsOf(h);
        const ProcRecord* between = newestRecord(later, X, t0 + 7 * kSecond);
        second = newestRecord(later, X, t0 + 10 * kSecond);
        expect(between && between->isEnded() && second && !second->isEnded() && later.size() == 3,
               L"a start that arrives late is recorded as over, and leaves the present owner alone");
        h.stop();
    }
    {   // the same id twice within a second, and the process that is asked is already the second
        ProcessHistory::Config c = quiet();
        const u64 created = t0 + kSecond / 2;
        c.sources.process = [created](u32, ProcessHistory::Alive& out) {
            out.created = created;
            out.path = L"D:\\Real\\x.exe";
            return true;
        };
        ProcessHistory h;
        h.start(c, nullptr);
        h.onLife(life(Start, t0, Y, 0, L"x.exe", L"x.exe first"));
        h.onLife(life(End, t0 + kSecond / 10, Y, 0, L"x.exe", L"", 0, 1));
        h.onLife(life(Start, created + kSecond / 100, Y, 0, L"x.exe", L"x.exe second"));
        h.flush();
        const std::vector<ProcRecord> all = recordsOf(h);
        const ProcRecord* first = newestRecord(all, Y, t0);
        const ProcRecord* second = newestRecord(all, Y, created);
        expect(all.size() == 2 && first && first->startFromEvent && first->isEnded() && first->exitCode == 1,
               L"of two processes in quick succession the first keeps its own time and end",
               counted(all.size(), L"records"));
        expect(second && !second->isEnded() && !second->startFromEvent && second->path == L"D:\\Real\\x.exe" &&
                   !second->pathGuessed,
               L"and the second is the one that could be asked");
        h.stop();
    }
    {   // a parent that starts a child and is gone at once, and whose id goes to somebody else
        ProcessHistory h;
        h.start(quiet(), nullptr);
        h.onLife(life(Start, t0, P, 0, L"mother.exe", L"mother.exe"));
        h.onLife(life(Start, t0 + kSecond / 10, Z, P, L"child.exe", L"child.exe"));
        h.onLife(life(End, t0 + kSecond / 5, P, 0, L"mother.exe"));
        h.onLife(life(Start, t0 + kSecond, P, 0, L"heir.exe", L"heir.exe"));
        h.flush();
        const std::vector<ProcRecord> all = recordsOf(h);
        const ProcRecord* child = newestRecord(all, Z);
        expect(child && child->parentStart == t0, L"a child is linked to the process that had the id when it started, "
                                                  L"not to the one that got it a second later");
        h.stop();
    }
    {   // records from the files whose id belongs to other processes now
        const HistoryFolder folder;
        std::string lines = "V\t1\n";
        for (const ProcRecord& r :
             {recorded(X, t0 - 5000 * kSecond, L"old.exe"), recorded(X, t0 - 900 * kSecond, L"older-boot.exe"),
              recorded(Y, t0, L"still-here.exe")})
            lines += hist::startLine(r);
        folder.write(hist::pieceName(hist::pieceKey(hist::dayOf(nowFileTime()), 1)), lines);
        ProcessHistory h;
        h.start(quiet(folder.path), nullptr);
        // some process with that id ended: nobody knows which
        h.onLife(life(End, t0 + 60 * kSecond, X, 0, L"who.exe", L"", 0, 9));
        h.onSnapshot(
            sample(t0 + 100 * kSecond, {row(X, 0, t0 + 50 * kSecond, L"new.exe"), row(Y, X, t0, L"still-here.exe")}));
        h.stop();
        std::vector<ProcRecord> all;
        historyLoad(folder.path, all, 0);
        size_t unseen = 0;
        for (const ProcRecord& r : all)
            unseen += r.pid == X && r.endNotSeen() && !r.hasExitCode;
        const ProcRecord* now = newestRecord(all, X);
        const ProcRecord* same = newestRecord(all, Y);
        expect(all.size() == 4 && unseen == 2,
               L"records of an earlier run whose id has a new owner are closed, all of them, and stay closed",
               counted(unseen, L"closed"));
        expect(now && now->start == t0 + 50 * kSecond && !now->isEnded(),
               L"the new owner has a record of its own, and an end from before the sample that shows it is not taken "
               L"for its end");
        expect(same && !same->isEnded() && same->id == recordId(t0, Y),
               L"a process that still runs carries on with its record");
    }
}

void testSamples() {
    const u64 t0 = nowFileTime() - 600 * kSecond;
    const u32 P = 0x3FFE0010, Q = 0x3FFE0020, R = 0x3FFE0030;
    ProcessHistory h;
    h.start(quiet(), nullptr);
    const u64 newTime = t0 + 10 * kSecond + kSecond / 2;
    // the child first: order must not matter
    h.onSnapshot(sample(t0 + 10 * kSecond, {row(Q, P, t0 + 5 * kSecond, L"child.exe"), row(P, 0, t0, L"parent.exe")}));
    ProcRow gone = row(Q, P, t0 + 5 * kSecond, L"child.exe");
    gone.hasExitCode = true;
    gone.exitCode = 3;
    h.onSnapshot(sample(t0 + 11 * kSecond, {row(P, 0, t0, L"parent.exe"), row(R, P, newTime, L"new.exe")}, {gone}));
    h.flush();
    const std::vector<ProcRecord> all = recordsOf(h);
    const ProcRecord* parent = newestRecord(all, P);
    const ProcRecord* child = newestRecord(all, Q);
    const ProcRecord* fresh = newestRecord(all, R);
    if (!expect(parent && child && fresh, L"processes found at samples are recorded")) return;
    expect(child->parentId == parent->id, L"a child listed before its parent in the same sample is still linked to it");
    expect(!child->exact && child->endKind == EndKind::Approximate,
           L"an end noticed at a sample is marked approximate");
    expect(child->hasExitCode && child->exitCode == 3, L"and keeps the exit code the sampler read");
    expect(fresh->parentId == parent->id && fresh->start == newTime && fresh->origin.name == L"parent.exe",
           L"a new process carries its true start time and its parent", fresh->origin.detail);
    expect(!h.exactCapture(), L"without a kernel trace the history says that it is not seeing every start");
    Snapshot failed = sample(t0 + 11 * kSecond + 1, {});
    failed.valid = false;
    h.onSnapshot(failed);
    const ProcessHistory::Shared still = h.record(parent->id);
    expect(still && !still->isEnded(), L"a sample for which the kernel gave no process list ends nothing");
    // A service that was described before the service manager had been heard is named when it has.
    ProcRow manager = row(P + 1, 0, t0, inWindows(L"System32\\services.exe")),
            host = row(P + 2, P + 1, t0 + kSecond, inWindows(L"System32\\svchost.exe"));
    h.onSnapshot(sample(t0 + 12 * kSecond, {row(P, 0, t0, L"parent.exe"), manager, host}));
    h.flush();
    host.services = std::make_shared<const std::vector<std::wstring>>(std::vector<std::wstring>{L"Themes", L"Other"});
    h.onSnapshot(sample(t0 + 13 * kSecond, {row(P, 0, t0, L"parent.exe"), manager, host}));
    h.flush();
    const std::vector<ProcRecord> named = recordsOf(h);
    const ProcRecord* service = newestRecord(named, P + 2);
    expect(service && service->origin.target.name == L"Themes" && service->origin.others == 1,
           L"a service is named as soon as the service manager has said which it is",
           service ? service->origin.detail : L"");
    h.stop();
}

void testTracer() {
    EventTracer tracer;   // (never started: that would take administrator rights)
    ProcessHistory h;
    h.start(quiet(), tracer);
    const u64 t0 = nowFileTime() - 100 * kSecond;
    h.onLife(life(Start, t0, 0x3FF50010, 0, L"x.exe", L"x.exe"));
    expect(h.flush() && h.count() == 1, L"events are recorded, and asking the tracer about them does no harm");
    expect(!h.exactCapture(), L"but nobody claims that every start is seen");
    h.stop();
    h.start(quiet(), tracer);
    expect(h.accepting() && h.count() == 0, L"stopped and started again, the history begins anew");
    // One tracer tells its events to one listener. A second history does without, and says so.
    ProcessHistory second;
    second.start(quiet(), tracer);
    expect(h.status().problem.empty() && !second.status().problem.empty(),
           L"a second history on the same trace knows that it does not see every start", second.status().problem);
    second.stop();
    h.stop();
    second.start(quiet(), tracer);
    expect(second.status().problem.empty(), L"once the first has gone, it does", second.status().problem);
    second.stop();
}

// ================================================================ a step at a time
// A history without threads on a computer that is made up altogether: its clocks go when the test says
// so, its trace and its program files are what the test says they are.
struct MadeUpTrace final : ProcessHistory::Trace {
    bool on = true;
    u64 lost = 0;
    bool running() const override { return on; }
    u64 eventsLost() const override { return lost; }
    std::wstring processImagePath(u32 pid, u64) const override {
        return pid % 2 ? std::wstring() : L"D:\\Traced\\tool.exe";
    }
    std::wstring processName(u32 pid, u64) const override { return format(L"creator %u.exe", pid & 0xF); }
};
struct Stepped {
    double seconds = 100;
    u64 now = timeOf(2025, 6, 10);
    std::shared_ptr<MadeUpTrace> trace = std::make_shared<MadeUpTrace>();
    ProcessHistory::ProgramFile file{true, L"as it was", 1000, 0};
    int checks = 0;
    ProcessHistory h;

    ProcessHistory::Config config(const std::wstring& dir = {}) {
        ProcessHistory::Config c = quiet(dir);
        c.ownThreads = false;
        c.checkFiles = true;
        c.sources.seconds = [this] {
            return seconds;
        };
        c.sources.now = [this] {
            return now;
        };
        c.sources.trace = trace;
        c.sources.programFile = [this](const std::wstring&) {
            return file;
        };
        c.sources.check = [this](const std::wstring& path, const std::function<bool()>& giveUp) {
            ++checks;
            ProcessHistory::CheckedFile f;
            if (giveUp()) return f;
            f.sign = SignState::Valid;
            f.signer = L"Signer of " + baseName(path);
            f.sha256 = std::wstring(64, static_cast<wchar_t>(L'0' + checks));
            return f;
        };
        return c;
    }
    int steps() {   // everything that is due now
        int n = 0;
        while (n < 10000 && h.step())
            ++n;
        return n;
    }
    void pass(double s) {
        seconds += s;
        now += static_cast<u64>(s * static_cast<double>(kSecond));
    }
};

void testSteps() {
    constexpr u32 X = 0x3FF20010, Y = 0x3FF20012, Z = 0x3FF20014;
    Stepped s;
    s.h.start(s.config(), nullptr);
    CHECK(s.h.exactCapture() && !s.h.step());
    // A start waits a tenth of a second: the image load that names the program file comes behind it.
    ProcLife begins = life(Start, s.now, X, 0, L"tool.exe", L"tool.exe /x", 0x3FF20003);
    s.h.onLife(begins);
    CHECK(!s.h.step() && s.h.count() == 0 && !s.h.flush());
    s.pass(0.05);
    CHECK(!s.h.step() && s.h.count() == 0);
    s.pass(0.06);
    CHECK(s.h.step() && s.h.count() == 1);
    const u64 id = recordId(begins.time, X);
    ProcessHistory::Shared r = s.h.record(id);
    if (!CHECK(r)) return;
    expect(r->path == L"D:\\Traced\\tool.exe" && !r->pathGuessed && r->creatorName == L"creator 3.exe",
           L"what only the trace knows of a process that has gone", r->path + L" | " + r->creatorName);
    CHECK(!r->origin.described && r->sign == SignState::Unknown);
    // Then, one after the other: what started it, and its program file.
    CHECK(s.h.step() && s.h.record(id)->origin.described && s.h.record(id)->sign == SignState::Unknown);
    CHECK(s.h.step() && s.checks == 1);
    r = s.h.record(id);
    CHECK(r->sign == SignState::Valid && r->signer == L"Signer of tool.exe" && r->sha256 == std::wstring(64, L'1') &&
          !r->fileChanged);
    CHECK(!s.h.step() && s.h.flush());

    // The same file in the same state is not read twice. One that was written after the start is another one.
    const u64 startOfY = s.now;
    s.h.onLife(life(Start, startOfY, Y, 0, L"tool.exe"));
    s.pass(1);
    CHECK(s.steps() == 3 && s.checks == 1 && s.h.record(recordId(startOfY, Y))->sha256 == std::wstring(64, L'1'));
    s.h.onLife(life(Start, s.now, Z, 0, L"tool.exe"));
    s.file.state = L"written since";
    s.file.changed = s.now + 1;
    s.pass(1);
    CHECK(s.steps() == 3 && s.checks == 2);
    r = s.h.record(recordId(s.now - kSecond, Z));
    CHECK(r && r->fileChanged && r->sha256 == std::wstring(64, L'2'));
    // One that is gone, and one too large to read through.
    s.file.there = false;
    s.h.onLife(life(Start, s.now, Z + 2, 0, L"tool.exe"));
    s.pass(1);
    s.steps();
    CHECK(s.checks == 2 && s.h.record(recordId(s.now - kSecond, Z + 2))->sign == SignState::Error);
    s.file = {true, L"huge", 1ull << 40, 0};
    s.h.onLife(life(Start, s.now, Z + 4, 0, L"tool.exe"));
    s.pass(1);
    s.steps();
    CHECK(s.checks == 2 && s.h.record(recordId(s.now - kSecond, Z + 4))->sign == SignState::Unknown);

    // While the trace runs, the end of a process is its to report. One that three samples lack has ended without.
    const u64 noticed = s.now;
    for (int i = 0; i < 3; ++i) {
        CHECK(!s.h.record(id)->isEnded());
        s.h.onSnapshot(sample(s.now, {row(Y, 0, startOfY, L"D:\\Traced\\tool.exe")}));
        s.pass(1);
    }
    r = s.h.record(id);
    CHECK(r->endKind == EndKind::Approximate && r->end == noticed);
    s.trace->lost = 1;
    CHECK(!s.h.exactCapture());
    s.h.stop();
    CHECK(!s.h.step() && !s.h.exactCapture());
}

void testStepsToDisk() {
    constexpr u32 X = 0x3FF10010;
    const HistoryFolder folder;
    const u64 firstDay = timeOf(2025, 6, 10);
    const auto linesIn = [&](u64 time) {
        const std::wstring name = hist::pieceName(hist::pieceKey(hist::dayOf(time), 1));
        return folder.files(name.c_str()).empty() ? std::string() : folder.read(name);
    };
    {
        Stepped s;
        s.h.start(s.config(folder.path), nullptr);
        s.steps();   // (looks at the files: there is nothing to delete)
        s.h.onLife(life(Start, s.now, X, 0, L"tool.exe", L"tool.exe first"));
        s.pass(0.5);
        s.steps();
        CHECK(s.h.count() == 1 && folder.files(L"processes-*").empty());   // lines are collected for a moment
        s.pass(2);
        CHECK(s.steps() == 1 && linesIn(firstDay).find("tool.exe first") != std::string::npos);

        // The next day has a file of its own.
        s.pass(86'400);
        s.h.onLife(life(Start, s.now, X + 2, 0, L"tool.exe", L"tool.exe second"));
        s.pass(3);
        s.steps();
        s.pass(3);
        s.steps();
        CHECK(linesIn(firstDay).find("second") == std::string::npos &&
              linesIn(s.now).find("tool.exe second") != std::string::npos && folder.files(L"processes-*").size() == 2);

        // What has not been recorded when the history stops is recorded then, and written.
        s.h.onLife(life(Start, s.now, X + 4, 0, L"tool.exe", L"tool.exe third"));
        CHECK(!s.h.step());
        s.h.stop();
        CHECK(linesIn(s.now).find("tool.exe third") != std::string::npos);
    }
    {
        // Files older than they are to be kept go, and so does nothing else.
        Stepped s;
        ProcessHistory::Config c = s.config(folder.path);
        c.sweep = true;
        c.keepDays = 3;
        s.now = firstDay + 4 * kDay;
        s.h.start(c, nullptr);
        CHECK(s.h.count() == 3 && s.steps() >= 1 && linesIn(firstDay).empty() && !linesIn(firstDay + kDay).empty());

        // What the files left running may still run. Events wait for the first sample, which tells - but not for ever.
        s.h.onLife(life(Start, s.now, X + 6, 0, L"tool.exe"));
        s.pass(4.9);
        s.steps();
        CHECK(s.h.count() == 3);
        s.pass(0.2);
        s.steps();
        CHECK(s.h.count() == 4);
        s.h.stop();
    }
}

void testLimitsInMemory() {
    const u64 t0 = nowFileTime() - 5000 * kSecond;
    ProcessHistory::Config c = quiet();
    c.maxRecords = 100;
    ProcessHistory h;
    h.start(c, nullptr);
    const u32 base = 0x3FFB0000, longRunner = base + 1;
    h.onLife(life(Start, t0, longRunner, 0, L"service.exe", L"service.exe"));
    for (u32 i = 0; i < 2000; ++i) {
        h.onLife(life(Start, t0 + (i + 10) * kSecond, base + 10 + i, longRunner, L"short.exe", L"short.exe"));
        h.onLife(life(End, t0 + (i + 10) * kSecond + kSecond / 2, base + 10 + i, longRunner, L"short.exe"));
    }
    h.flush();
    const std::vector<ProcRecord> all = recordsOf(h);
    expect(all.size() <= 100 + 512 + 1, L"beyond the limit the oldest records go", counted(all.size(), L"records"));
    expect(newestRecord(all, longRunner) && newestRecord(all, base + 10 + 1999) && !newestRecord(all, base + 10),
           L"what still runs stays, however old");
    bool found = true;
    for (const ProcRecord& r : all)
        found = found && h.record(r.id) && h.record(r.id)->pid == r.pid;
    expect(found, L"and every record that is left is found by its id");
    h.stop();
}

// Lack of memory at every point of a sample in turn.
void testNoMemory() {
    const u64 t0 = nowFileTime() - 100 * kSecond;
    const u32 P = 0x3FFA0010, Q = P + 1, R = P + 2, S = P + 3;
    const Snapshot before = sample(t0 + 10 * kSecond, {row(P, 0, t0, L"p.exe"), row(Q, P, t0 + kSecond, L"q.exe")});
    const Snapshot during = sample(t0 + 11 * kSecond, {row(P, 0, t0, L"p.exe"), row(R, P, t0 + 10 * kSecond, L"r.exe"),
                                                       row(S, R, t0 + 10 * kSecond, L"s.exe")});
    const Snapshot after = sample(t0 + 12 * kSecond, {row(P, 0, t0, L"p.exe"), row(R, P, t0 + 10 * kSecond, L"r.exe"),
                                                      row(S, R, t0 + 10 * kSecond, L"s.exe")});
    long failures = 0;
    bool consistent = true;
    for (long n = 0; n < 5000; ++n) {
        ProcessHistory h;
        h.start(quiet(), nullptr);
        h.onSnapshot(before);
        g_failIn = n;
        h.onSnapshot(during);
        const bool failed = g_failIn < 0;
        g_failIn = -1;
        h.onSnapshot(after);
        h.flush();
        const std::vector<ProcRecord> all = recordsOf(h);
        const ProcRecord *p = newestRecord(all, P), *q = newestRecord(all, Q), *r = newestRecord(all, R),
                         *s = newestRecord(all, S);
        bool good = all.size() == 4 && p && q && r && s && !p->isEnded() && q->isEnded() && !r->isEnded() &&
                    !s->isEnded() && r->parentId == p->id && s->parentId == r->id && s->origin.described;
        for (const ProcRecord& one : all)
            good = good && h.record(one.id) && h.record(one.id)->pid == one.pid;
        consistent = consistent && good;
        h.stop();
        if (!failed) break;
        ++failures;
    }
    expect(failures > 20, L"a sample asks for memory at many points", format(L"%ld", failures));
    expect(consistent, L"whichever of them fails, the records stay consistent and the next sample completes them");
}

void testManyThreads() {
    const u64 t0 = nowFileTime() - 100'000 * kSecond;
    const u32 base = 0x3FF00000, count = 4000;
    ProcessHistory h;
    h.start(quiet(), nullptr);
    std::atomic<bool> over{false};
    std::thread events([&] {
        for (u32 i = 0; i < count; ++i) {
            h.onLife(life(Start, t0 + i * kSecond, base + i, 0, L"x.exe", L"x.exe"));
            h.onLife(life(End, t0 + i * kSecond + kSecond / 2, base + i, 0, L"x.exe", L"", 0, i));
        }
        over = true;
    });
    size_t asked = 0;
    while (!over || asked < 50) {
        for (const auto& r : h.snapshotRecords())
            if (!r) expect(false, L"no record is ever missing");
        h.onSnapshot(sample(t0, {}));   // (older than all of them: it says nothing about them)
        h.mothers();
        ++asked;
    }
    events.join();
    expect(h.flush(), L"all of it is recorded in the end");
    const std::vector<ProcRecord> all = recordsOf(h);
    size_t right = 0;
    for (const ProcRecord& r : all)
        right += r.endKind == EndKind::Exact && r.exitCode == r.pid - base;
    expect(all.size() == count && right == count, L"every process once, each with its own end",
           counted(right, L"right"));
    expect(!h.status().eventsLost && !h.status().itemsFailed, L"and none is lost");
    h.stop();
}

// ================================================================ more than one recorder, and none that writes
void testOneWriter() {
    const HistoryFolder folder;
    const u64 t0 = nowFileTime() - 100 * kSecond;
    const u32 A = 0x3FF90010, B = 0x3FF90020;
    ProcessHistory first, second;
    first.start(quiet(folder.path), nullptr);
    second.start(quiet(folder.path), nullptr);
    const ProcessHistory::Status refused = second.status();
    expect(first.status().saving && !refused.saving && refused.otherWriter && !refused.problem.empty(),
           L"the second is refused as a writer, and says so", refused.problem);
    first.onSnapshot(sample(t0 + kSecond, {row(A, 0, t0, L"a.exe")}));
    second.onSnapshot(sample(t0 + kSecond, {row(B, 0, t0, L"b.exe")}));
    expect(first.flush() && !second.flush(), L"what it records does not reach the files, and flush() says so");
    size_t added = 0;
    expect(!second.importTrace({life(Start, t0, A, 0, L"x.exe")}, added) && !added,
           L"so it does not take a recorded trace, which would then be deleted");
    expect(!second.clear().empty() && second.count() == 1, L"nor does it clear files that are not its own");
    std::vector<ProcRecord> all;
    historyLoad(folder.path, all, 0);
    expect(all.size() == 1 && all[0].pid == A, L"the files hold what the first recorded",
           counted(all.size(), L"records"));
    first.stop();
    expect(second.flush() && second.status().saving && second.status().problem.empty(),
           L"when the first has gone, the second takes over", second.status().problem);
    historyLoad(folder.path, all, 0);
    expect(newestRecord(all, A) && newestRecord(all, B), L"with what it had recorded until then",
           counted(all.size(), L"records"));
    second.stop();
    expect(folder.files(L"*.lock").empty(), L"nothing stays locked");
}

void testReadOnly() {
    const HistoryFolder folder;
    const u64 t0 = nowFileTime() - 100 * kSecond;
    const u32 A = 0x3FF80010, B = 0x3FF80020;
    folder.write(L"processes-20200101.tsv", "V\t1\n" + hist::startLine(recorded(A, timeOf(2020, 1, 1), L"old.exe")));
    const std::wstring before = folder.inventory();
    ProcessHistory::Config c = quiet(folder.path);
    c.readOnly = c.sweep = true;
    c.keepDays = 1;
    {
        ProcessHistory h;
        h.start(c, nullptr);
        expect(h.count() == 1, L"it shows what the files hold");
        h.onSnapshot(sample(t0 + kSecond, {row(B, 0, t0, L"b.exe")}));
        expect(h.flush() && h.count() == 2, L"and what runs now");
        expect(!h.clear().empty() && h.count() == 2, L"it does not clear files it only reads", h.clear());
        h.stop();
    }
    expect(folder.inventory() == before, L"the files are exactly as they were, and no other is there",
           folder.inventory());

    c = quiet(folder.path);
    c.keepOnDisk = false;
    ProcessHistory h;
    h.start(c, nullptr);
    expect(h.count() == 1, L"with \"keep on disk\" off, what was kept before is still shown");
    h.onSnapshot(sample(t0 + kSecond, {row(B, 0, t0, L"b.exe")}));
    h.flush();
    expect(folder.inventory(L"processes-*") == before,
           L"nothing is written, and nothing deleted that nobody asked to be", folder.inventory());
    c.keepOnDisk = true;
    h.configure(c);
    h.flush();
    std::vector<ProcRecord> all;
    historyLoad(folder.path, all, 0);
    expect(newestRecord(all, B) != nullptr, L"switched on again, what runs is written down in full");
    c.sweep = true;
    c.keepDays = 30;
    h.configure(c);
    h.flush();
    expect(folder.files(L"processes-2020*").empty(), L"told to delete old files, it does so at once",
           joined(folder.files(L"processes-*")));
    h.stop();
}

// The file with the start of a process that runs for long is deleted: its record must not go with it.
void testLongRunner() {
    const HistoryFolder folder;
    const u64 t0 = nowFileTime() - 20'000 * kSecond;
    const u32 base = 0x3FF70000, longRunner = base + 1;
    ProcessHistory::Config c = quiet(folder.path);
    c.sweep = true;
    c.maxDiskMb = 1;
    ProcessHistory h;
    h.start(c, nullptr);
    h.onLife(life(Start, t0, longRunner, 0, L"service.exe", L"service.exe --the-first"));
    const std::wstring longLine(1500, L'c');
    for (int batch = 0; batch < 10; ++batch) {
        for (u32 i = 0; i < 200; ++i) {
            const u32 pid = base + 10 + batch * 200 + i;
            const u64 at = t0 + (batch * 200 + i + 1) * kSecond;
            h.onLife(life(Start, at, pid, longRunner, L"cc.exe", longLine));
            h.onLife(life(End, at + kSecond / 2, pid, longRunner, L"cc.exe"));
        }
        h.flush();
    }
    expect(folder.historyBytes() <= (1u << 20), L"three times the limit was recorded, and the files stay within it",
           format(L"%llu bytes", folder.historyBytes()));
    h.stop();
    std::vector<ProcRecord> all;
    const HistoryReadResult r = historyLoad(folder.path, all, 0);
    const ProcRecord* service = newestRecord(all, longRunner);
    expect(all.size() < 1500 && !r.linesRejected, L"the oldest processes are gone from the files",
           counted(all.size(), L"records"));
    expect(service && !service->isEnded() && service->exact && service->commandLine == L"service.exe --the-first" &&
               service->origin.described,
           L"the one that still runs is not, and nothing of it is lost");
}

// ================================================================ analysis
void testMothers() {
    const u64 t0 = 1'000'000 * kSecond, now = t0 + 10'000 * kSecond;
    std::vector<ProcRecord> all;
    auto add = [&](u64 id, u32 pid, const wchar_t* name, u64 start, double lived, u64 parentId,
                   OriginKind kind = OriginKind::Parent, const wchar_t* originName = L"") -> ProcRecord& {
        ProcRecord r = rec(pid, name);
        r.id = id;
        r.start = start;
        r.endKind = lived >= 0 ? EndKind::Exact : EndKind::Running;
        r.end = lived >= 0 ? start + (u64)(lived * (double)kSecond) : 0;
        r.parentId = parentId;
        r.origin.kind = kind;
        r.origin.name = originName;
        all.push_back(r);
        return all.back();
    };
    add(1, 100, L"taskhostw.exe", t0, -1, 0, OriginKind::Service, L"Schedule");
    // a task runs a launcher three times; each time it starts two helpers and is gone
    for (u32 run = 0; run < 3; ++run) {
        const u64 base = 10 + run * 10ull, at = t0 + (100 + run * 600ull) * kSecond;
        add(base, 200 + run, L"launcher.exe", at, 2.0, 1, OriginKind::ScheduledTask, L"\\Vendor\\Check");
        add(base + 1, 300 + run, L"helper.exe", at + kSecond, 0.5, base);
        add(base + 2, 400 + run, L"conhost.exe", at + kSecond, 0.6, base);
    }
    // stays, and keeps launching short-lived children
    add(50, 500, L"daemon.exe", t0, -1, 0, OriginKind::Service, L"Daemon");
    for (u32 i = 0; i < 4; ++i)
        add(60 + i, 600 + i, L"probe.exe", t0 + (50 + i * 60ull) * kSecond, 0.2, 50);
    // an ordinary program with one long-lived child: not a mother
    add(70, 700, L"editor.exe", t0, -1, 0, OriginKind::Shell);
    add(71, 701, L"plugin.exe", t0 + kSecond, -1, 70);
    // ended at some time nobody saw, with children that did, too
    add(80, 800, L"explorer.exe", t0, 0, 0).endKind = EndKind::NotSeen;
    all.back().end = 0;
    for (u32 i = 0; i < 5; ++i) {
        ProcRecord& c = add(81 + i, 801 + i, L"app.exe", t0 + (i + 1) * kSecond, 0, 80);
        c.endKind = EndKind::NotSeen;
        c.end = 0;
    }

    const std::vector<MotherGroup> groups = historyMothers(all, now);
    const MotherGroup *launcher = nullptr, *daemon = nullptr;
    bool editor = false, explorer = false;
    for (const MotherGroup& g : groups) {
        if (g.name == L"launcher.exe") launcher = &g;
        if (g.name == L"daemon.exe") daemon = &g;
        editor = editor || g.name == L"editor.exe";
        explorer = explorer || g.name == L"explorer.exe";
    }
    if (expect(launcher && daemon, L"a program that starts others and exits is found, and one that stays and keeps "
                                   L"launching short-lived children")) {
        expect(launcher->exits && launcher->runs == 3 && launcher->typicalLifeSeconds == 2.0,
               L"with how often it ran, and for how long", format(L"%u runs", launcher->runs));
        expect(launcher->children.size() == 2 && launcher->children[0].second == 3,
               L"its children are grouped and counted");
        expect(launcher->restartedBy.kind == OriginKind::ScheduledTask &&
                   launcher->restartedBy.name == L"\\Vendor\\Check",
               L"what would start it again is named", launcher->restartedBy.name);
        expect(launcher->restartedById == launcher->latestId && launcher->latestId == 30,
               L"with the record that says so");
        expect(!daemon->exits && daemon->runs == 4 && daemon->restartedBy.kind == OriginKind::Service,
               L"the one that stays is counted by its children");
        expect(daemon->runningTree.size() == 1 && daemon->runningTree[0].pid == 500,
               L"what of it is still running is listed for ending the tree");
    }
    expect(!editor, L"an ordinary program with a long-lived child is not called a mother");
    expect(!explorer, L"nor is one whose end, and whose children's ends, nobody saw: how long they lived is not known");

    // A file can say that A started B and B started A.
    std::vector<ProcRecord> circle{rec(1, L"a.exe"), rec(2, L"b.exe")};
    circle[0].id = circle[1].parentId = 1;
    circle[1].id = circle[0].parentId = 2;
    for (ProcRecord& r : circle)
        r.start = t0;
    expect(historyAncestry(circle, 1).size() == 2, L"a circle of parents is gone round once",
           counted(historyAncestry(circle, 1).size(), L"steps"));
    for (u32 i = 0; i < 3; ++i) {
        ProcRecord c = rec(10 + i, L"c.exe");
        c.id = 10 + i;
        c.parentId = 1;
        c.start = c.end = t0;
        c.endKind = EndKind::Exact;
        circle.push_back(c);
    }
    const std::vector<MotherGroup> round = historyMothers(circle, now);
    expect(round.size() == 1 && round[0].runningTree.size() == 2, L"also when looking for what still runs");

    ProcRecord parent = rec(1, L"p.exe"), child = rec(2, L"c.exe");
    parent.id = child.parentId = 1;
    child.id = 2;
    auto gone = [&](EndKind parentEnd, u64 parentTime, EndKind childEnd, u64 childTime) {
        parent.endKind = parentEnd;
        parent.end = parentTime;
        child.endKind = childEnd;
        child.end = childTime;
        const auto chain = historyAncestry({parent, child}, 2);
        return chain.size() == 2 && chain[1].goneBeforeChildEnded;
    };
    expect(gone(EndKind::Exact, 5, EndKind::Exact, 9) && !gone(EndKind::Exact, 9, EndKind::Exact, 5),
           L"a parent that ended before its child is marked");
    expect(gone(EndKind::NotSeen, 0, EndKind::Running, 0), L"so is one that is gone while the child runs");
    expect(!gone(EndKind::NotSeen, 0, EndKind::Exact, 9) && !gone(EndKind::Exact, 5, EndKind::NotSeen, 0),
           L"when nobody saw one of them end, nothing is claimed");
}

// Which of the processes a record says were running would be ended now. (Only decided: nothing is ended.)
void testEndTree() {
    using hist::sameProgramName;
    expect(sameProgramName(L"cmd.exe", L"CMD.EXE") && sameProgramName(L"averylongprogr", L"averylongprogramname.exe"),
           L"a name matches whole, or cut off where the kernel cuts it");
    expect(!sameProgramName(L"averylongprog", L"averylongprogramname.exe") && !sameProgramName(L"cmd", L"cmd.exe") &&
               !sameProgramName(L"cmd.exe", L"cmd.com"),
           L"a shorter piece of a name is another name");

    const u64 t0 = nowFileTime() - 1000 * kSecond;
    const u32 self = 60;
    ProcRow critical = row(40, 10, t0 + 30 * kSecond, L"csrss.exe");
    critical.flags |= PF_Critical;
    const Snapshot now =
        sample(t0 + 500 * kSecond,
               {row(10, 1, t0, L"mother.exe"), row(20, 10, t0 + 10 * kSecond, L"child.exe"),
                row(30, 1, t0 + 400 * kSecond, L"child.exe"), critical, row(50, 10, t0 + 40 * kSecond, L"another.exe"),
                row(self, 10, t0 + 50 * kSecond, L"taskwarden.exe")});
    const std::vector<RunningProc> tree{{10, t0, L"mother.exe"},
                                        {20, t0 + 10 * kSecond + kSecond / 10, L"child.exe"},
                                        {30, t0 + 20 * kSecond, L"child.exe"},
                                        {40, t0 + 30 * kSecond, L"csrss.exe"},
                                        {50, t0 + 40 * kSecond, L"helper.exe"},
                                        {self, t0 + 50 * kSecond, L"taskwarden.exe"},
                                        {70, t0 + 60 * kSecond, L"gone.exe"}};
    const hist::EndTreePlan plan = hist::planEndTree(now, tree, self);
    std::wstring targets;
    for (const auto& t : plan.targets)
        targets += format(L"%u ", t.ref.pid);
    expect(targets == L"20 10 ",
           L"the ones that are still themselves, the youngest first; not one whose id has gone to another program, nor "
           L"this program",
           targets);
    expect(plan.critical == L"csrss.exe", L"one that Windows cannot do without is named and left alone", plan.critical);
    expect(plan.targets.size() == 2 && plan.targets[0].ref == ProcRef(20, t0 + 10 * kSecond) &&
               plan.targets[1].name == L"mother.exe",
           L"each as the process that runs now");
    expect(hist::stillRunning(now, 30, t0 + 20 * kSecond, L"child.exe") == nullptr &&
               hist::stillRunning(now, 20, t0 + 10 * kSecond, L"") && !hist::stillRunning(now, 99, t0, L""),
           L"the same name and id are not enough: it has to have started at that time");
    expect(hist::ownerAt(now, 20, t0 + 300 * kSecond) && hist::ownerAt(now, 20, t0 + 10 * kSecond - kSecond / 2) &&
               !hist::ownerAt(now, 20, t0) && !hist::ownerAt(now, 99, t0),
           L"who had an id at a time");
    expect(hist::planEndTree(sample(t0, {}), tree, self).targets.empty(),
           L"where nothing runs, nothing would be ended");
}

// ================================================================ a recorded trace (capture from boot)
void testImport() {
    const u64 t0 = nowFileTime() - 7200 * kSecond;   // two hours ago: "Windows started"
    const u32 SVC = 0x3FFD0010, HOST = 0x3FFD0020, TASK = 0x3FFD0030;
    const u32 FLASH = 0x3FFD0040, STAYS = 0x3FFD0050, OLD = 0x3FFD0060;
    ProcessHistory h;
    h.start(quiet(), nullptr);
    // What a sample knows before the trace is read: one process that is still running, found late.
    const Snapshot now = sample(nowFileTime(), {row(STAYS, HOST, t0 + 40 * kSecond, L"stays.exe")});
    h.onSnapshot(now);
    h.flush();

    std::vector<ProcLife> lives;
    auto add = [&](ProcLife::What what, u64 time, u32 pid, u32 ppid, const wchar_t* name, const std::wstring& cmd,
                   const std::wstring& path = L"", u32 exitCode = 0) {
        ProcLife l = life(what, time, pid, ppid, name, cmd, 0, exitCode);
        l.session = pid == STAYS ? 1 : 0;
        l.imagePath = path;
        lives.push_back(l);
    };
    const std::wstring services = inWindows(L"System32\\services.exe"), svchost = inWindows(L"System32\\svchost.exe"),
                       cmd = inWindows(L"System32\\cmd.exe");
    add(Running, t0, OLD, 0, L"smss.exe", L"");   // there already when the trace began
    add(Start, t0 + 1 * kSecond, SVC, OLD, L"services.exe", services, services);
    add(Start, t0 + 2 * kSecond, HOST, SVC, L"svchost.exe", svchost + L" -k netsvcs -p -s Schedule", svchost);
    add(Start, t0 + 30 * kSecond, TASK, HOST, L"cmd.exe", cmd + L" /c flash.cmd", cmd);
    add(Start, t0 + 30 * kSecond + kSecond / 10, FLASH, TASK, L"flash.exe", L"\"C:\\Programs\\flash.exe\" --once");
    add(End, t0 + 30 * kSecond + kSecond / 2, FLASH, TASK, L"flash.exe", L"", L"", 5);
    add(End, t0 + 31 * kSecond, TASK, HOST, L"cmd.exe", L"", L"", 0);
    // the one the sample knows
    add(Start, t0 + 40 * kSecond + kSecond / 100, STAYS, HOST, L"stays.exe", L"\"C:\\Programs\\stays.exe\" --service");
    // an id that is used twice more,
    add(Start, t0 + 50 * kSecond, FLASH, 0, L"again.exe", L"\"C:\\Programs\\again.exe\"");
    // without the trace seeing an end
    add(Start, t0 + 60 * kSecond, FLASH, 0, L"thrice.exe", L"\"C:\\Programs\\thrice.exe\"");

    size_t added = 0;
    expect(h.importTrace(lives, added), L"a running history takes a recorded trace");
    h.flush();
    h.onSnapshot(now);   // what the trace left running is not there
    std::vector<ProcRecord> all = recordsOf(h);
    expect(added == 7 && all.size() == 8, L"processes the history did not know are added",
           format(L"%zu added, %zu records", added, all.size()));
    const ProcRecord* flash = newestRecord(all, FLASH, t0 + 30 * kSecond + kSecond / 10);
    const ProcRecord* task = newestRecord(all, TASK);
    const ProcRecord* host = newestRecord(all, HOST);
    const ProcRecord* stays = newestRecord(all, STAYS);
    const ProcRecord* old = newestRecord(all, OLD);
    const ProcRecord* again = newestRecord(all, FLASH, t0 + 50 * kSecond);
    if (!expect(flash && task && host && stays && old && again, L"each is in the history")) return;
    expect(
        flash->exact && flash->fromBoot && flash->endKind == EndKind::Exact && flash->exitCode == 5 &&
            flash->lifetime(0).value_or(99) < 1.0,
        L"a process that lived for a moment long before this program ran is there, with its exact times and exit code");
    expect(flash->parentId == task->id && task->parentId == host->id,
           L"the chain of who started whom is rebuilt from the trace");
    expect(host->path == svchost && !host->pathGuessed, L"the program path the trace carries is used", host->path);
    expect(task->origin.kind == OriginKind::ScheduledTask,
           L"a process whose parent ran the Task Scheduler service is seen as a task, from the parent's command line "
           L"alone",
           task->origin.detail);
    expect(host->origin.kind == OriginKind::Service && host->origin.name == L"Schedule",
           L"a service host that has gone is named from its command line", host->origin.detail);
    expect(stays->exact && stays->fromBoot && !stays->isEnded() && stays->start == t0 + 40 * kSecond &&
               !stays->commandLine.empty(),
           L"a process a sample already knew is not added twice: the trace adds its command line and marks its start "
           L"as seen");
    expect(host->endNotSeen() && !old->exact && old->endNotSeen(),
           L"what the trace never saw end, and is not running now, is closed as 'ended, not seen when'");
    expect(again->endNotSeen(), L"so is a process whose id the trace shows going to another");
    const auto chain = h.ancestry(flash->id);
    expect(chain.size() == 5 && chain.back().rec.pid == OLD,
           L"the ancestry of a process from the trace reaches back to what was running when it began",
           counted(chain.size(), L"steps"));
    size_t twice = 0;
    h.importTrace(lives, twice);
    h.flush();
    expect(twice == 0 && h.count() == all.size(), L"reading the same trace again adds nothing",
           counted(twice, L"added"));

    // More than one batch, while others ask.
    std::vector<ProcLife> many;
    for (u32 i = 0; i < 3000; ++i)
        many.push_back(life(Start, t0 + (100 + i) * kSecond, 0x3FF60000 + i, 0, L"m.exe", L"m.exe"));
    expect(h.importTrace(many, added) && added == 3000, L"a long trace is taken as a whole", counted(added, L"added"));
    h.stop();
    expect(!h.importTrace(lives, added) && !added, L"a history that is not running takes nothing");
}

// ================================================================ search and export
void testText() {
    ProcRecord r = fullRecord();
    r.commandLine = L"tool.exe \"quoted, with comma\"\nsecond line";
    r.origin.detail = originSentence(r);
    const auto historyMatches = [](const ProcRecord& record, const wchar_t* filter) {
        return HistoryFilter(filter).matches(record);
    };
    expect(historyMatches(r, L"tool vendor") && historyMatches(r, L"4242") && historyMatches(r, L"17") &&
               !historyMatches(r, L"tool absent"),
           L"a filter matches when every word is found somewhere in the record");
    expect(HistoryFilter(L"  ").empty() && HistoryFilter(L"").matches(r) && !historyMatches(r, L"4243") &&
               !historyMatches(r, L"99999999999999999999"),
           L"an empty one matches everything, a number that is not there nothing");

    const std::wstring csv = historyCsvLine(r), header = historyCsvHeader();
    expect(csv.find(L"\"tool.exe \"\"quoted, with comma\"\" second line\"") != std::wstring::npos,
           L"CSV doubles quotes and keeps a record on one line", csv);
    expect(csv.find(L"\"2026-12-30T12:00:00.000Z\"") == 0, L"times are given in UTC, and say so", csv.substr(0, 40));
    const std::wstring json = historyJson(r);
    expect(json.find(L"\\\"quoted, with comma\\\"\\nsecond line") != std::wstring::npos && json.front() == L'{' &&
               json.back() == L'}',
           L"JSON escapes quotes and line breaks", json);
    size_t columns = 1, keys = 0;
    for (const wchar_t ch : header)
        columns += ch == L',';
    for (const wchar_t* key : {L"\"start\":", L"\"end\":", L"\"endState\":", L"\"creatorName\":", L"\"fromBootTrace\":",
                               L"\"signature\":", L"\"originEntry\":", L"\"id\":", L"\"parentId\":"})
        keys += json.find(key) != std::wstring::npos;
    expect(columns == 28 && keys == 9, L"both carry the same columns", format(L"%zu columns", columns));
    ProcRecord bare = recorded(1, timeOf(2026, 1, 2), L"x.exe");
    const std::wstring bareJson = historyJson(bare);
    expect(bareJson.find(L"\"exitCode\":null") != std::wstring::npos &&
               bareJson.find(L"\"endState\":\"running\"") != std::wstring::npos,
           L"what is not known is null, not 0");

    // A command line is another program's text. In a spreadsheet, a cell that begins with = + - or @
    // is a formula - one that can run programs. Such a cell is exported as plain text.
    ProcRecord formula = rec(4243, L"evil.exe", L"=cmd|' /c calc'!A1", 17);
    formula.user = L"@SUM(1+1)";
    const std::wstring line = historyCsvLine(formula);
    expect(line.find(L"\"'=cmd|") != std::wstring::npos && line.find(L"\"'@SUM") != std::wstring::npos,
           L"CSV: text from other programs that begins like a formula is exported as text", line);
    expect(line.find(L",\"=") == std::wstring::npos && line.find(L",\"@") == std::wstring::npos, L"and never as it is");
    expect(historyJson(formula).find(L"\"=cmd|") != std::wstring::npos, L"JSON has it unchanged");
    // an escape sequence, a character of two halves, and half a one
    ProcRecord odd = rec(4244, L"odd.exe", std::wstring(L"a\x1B[2J \xD83D\xDE00 ") + wchar_t(0xD800) + L"b");
    const std::wstring oddJson = historyJson(odd), oddCsv = historyCsvLine(odd);
    expect(oddJson.find(L"a\\u001b[2J \xD83D\xDE00 \\ud800b") != std::wstring::npos,
           L"JSON: control characters and halves of characters are spelled out", oddJson.substr(0, 60));
    expect(oddCsv.find(L'\x1B') == std::wstring::npos && oddCsv.find(L"a\xFFFD[2J \xD83D\xDE00 \xFFFD"
                                                                     L"b") != std::wstring::npos,
           L"CSV: a mark stands for each of them", oddCsv.substr(0, 200));
    expect(spreadsheetSafe(L"-1") == L"'-1" && spreadsheetSafe(L"+1") == L"'+1" &&
               spreadsheetSafe(L"plain = text") == L"plain = text" && spreadsheetSafe(L"").empty(),
           L"only a cell that begins with = + - @ is changed");

    expect(historyDuration(0.038) == L"38 ms" && historyDuration(4.2) == L"4.2 s" &&
               historyDuration(185) == L"3 min 05 s",
           L"durations read naturally");
    expect(historyDuration(7800) == L"2 h 10 min" && historyDuration(90'000) == L"1 d 1 h" &&
               historyDuration(-5) == L"0 ms",
           L"long ones, too, and one below zero");
    expect(historyDuration(1.8e12).find(L'-') == std::wstring::npos && historyDuration(std::nan("")) == L"0 ms",
           L"nor does an impossible one read as nonsense", historyDuration(1.8e12));
    expect(bare.lifetime(bare.start - 1) == 0.0 && bare.lifetime(bare.start + kSecond) == 1.0,
           L"a clock that was set back gives a life of 0 seconds");
    const std::wstring july = historyTime(timeOf(2026, 7, 1, 12), true),
                       january = historyTime(timeOf(2026, 1, 1, 12), true);
    SYSTEMTIME utc{}, local{};
    const u64 summer = timeOf(2026, 7, 1, 12);
    const FILETIME ft{(DWORD)summer, (DWORD)(summer >> 32)};
    FileTimeToSystemTime(&ft, &utc);
    SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local);
    expect(july == format(L"2026-%02u-%02u %02u:%02u:00", local.wMonth, local.wDay, local.wHour, local.wMinute) &&
               !january.empty(),
           L"local times are those of the season they are in", july + L" / " + january);
    expect(historyIsoTime(0).empty() && historyTime(0, true).empty() && historyTime(~0ull, true).empty(),
           L"no time, or one that cannot be, reads as nothing");

    const HistoryFolder folder;
    const std::wstring path = folder.file(L"export.json");
    folder.write(L"export.json", "what was there");
    expect(historyExport(path, true, std::vector<ProcRecord>{r, bare}).empty(), L"an export is written");
    const std::string written = folder.read(L"export.json");
    expect(written.starts_with("\xEF\xBB\xBF[\r\n") && written.ends_with("}\r\n]\r\n") &&
               folder.files(L"*").size() == 1,
           L"whole, in the place of what was there, and leaves nothing else behind");
    std::vector<std::shared_ptr<const ProcRecord>> many(3000, std::make_shared<const ProcRecord>(r));
    expect(historyExport(folder.file(L"many.csv"), false, many).empty() && folder.read(L"many.csv").size() > 1'000'000,
           L"a long one in pieces");
    {
        // (nobody may replace it)
        const Handle held(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        const std::wstring problem = historyExport(path, true, std::vector<ProcRecord>{bare});
        expect(!problem.empty() && folder.read(L"export.json") == written && folder.files(L"*").size() == 2,
               L"an export that fails leaves what was there, and no rubbish", problem);
    }
    expect(!historyExport(folder.path + L"\\no\\such\\place.csv", false, many).empty(),
           L"so does one with nowhere to go");
    // A name that is a second name of another file, or a link to it: the export takes the name, and the
    // other file keeps what it holds.
    const HistoryFolder elsewhere;
    elsewhere.write(L"precious.txt", "do not touch");
    const std::wstring precious = elsewhere.file(L"precious.txt");
    for (const bool link : {false, true}) {
        const std::wstring name = link ? L"link.csv" : L"second name.csv", target = folder.file(name);
        const bool made = link ? CreateSymbolicLinkW(target.c_str(), precious.c_str(),
                                                     SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0
                               : CreateHardLinkW(target.c_str(), precious.c_str(), nullptr) != 0;
        if (!made) {
            skip(name, L"it cannot be made here: " + errorMessage(GetLastError()));
            continue;
        }
        const std::wstring problem = historyExport(target, false, std::vector<ProcRecord>{bare});
        const DWORD attributes = GetFileAttributesW(target.c_str());
        expect(problem.empty() && elsewhere.read(L"precious.txt") == "do not touch" &&
                   !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) && folder.read(name).starts_with("\xEF\xBB\xBFstart,"),
               name + L" is replaced, not written through", problem);
    }
}

// One field of a CSV line and one JSON string: what every file and table of the program is made of.
void testFields() {
    using enum CsvQuotes;
    const auto same = [](const std::wstring& got, const wchar_t* wanted, const wchar_t* what,
                         const std::source_location& at = std::source_location::current()) {
        expect(got == wanted, what, got, at);
    };
    same(safeText(L"plain \u00E9 \u4E2D \xD83D\xDE00"), L"plain \u00E9 \u4E2D \xD83D\xDE00",
         L"text of any language stays as it is");
    same(safeText(L"a\x1B[2J\x07"
                  L"b"),
         L"a\xFFFD[2J\xFFFD"
         L"b",
         L"orders to a console do not");
    same(safeText(L"a\r\nb\tc"), L"a  b c", L"line breaks and tabs are blanks");
    same(safeText(L"a\x9B"
                  L"b\x202E"
                  L"c\x2066"),
         L"a\xFFFD"
         L"b\xFFFD"
         L"c\xFFFD",
         L"nor an order of one character, nor what turns the direction of writing");
    same(safeText(std::wstring(L"x") + wchar_t(0xD83D)), L"x\xFFFD", L"nor half a character at the end");
    same(safeText(std::wstring(1, wchar_t(0xDE00)) + L"x"), L"\xFFFDx", L"nor the other half at the beginning");
    CHECK(safeText(L"").empty() && isOrder(0) && isOrder(0x7F) && isOrder(0x9F) && !isOrder(L' ') && !isOrder(0xA0) &&
          !loneSurrogate(L"\xD83D\xDE00", 0) && !loneSurrogate(L"\xD83D\xDE00", 1));

    same(csvField(L"plain"), L"plain", L"CSV: quotes only where they are needed");
    same(csvField(L"plain", Always), L"\"plain\"", L"... or always");
    same(csvField(L"a,b"), L"\"a,b\"", L"a comma");
    same(csvField(L"say \"x\""), L"\"say \"\"x\"\"\"", L"a quote is doubled");
    same(csvField(L"a\r\nb"), L"a  b", L"a line break");
    same(csvField(L"=1+1"), L"'=1+1", L"a formula");
    same(csvField(L"  =1+1"), L"'  =1+1", L"a formula behind blanks");
    same(csvField(L"\t=1+1"), L"' =1+1", L"a formula behind a tab");
    same(csvField(L"@x"), L"'@x", L"another");
    same(csvField(L"-1,5"), L"\"'-1,5\"", L"and one with a comma in it");
    CHECK(csvField(L"").empty() && csvField(L"", Always) == L"\"\"" && csvField(L"a=b") == L"a=b");

    same(jsonString(L""), L"\"\"", L"JSON: nothing");
    same(jsonString(L"a \"b\" \\ c"), L"\"a \\\"b\\\" \\\\ c\"", L"quotes and backslashes");
    same(jsonString(L"a\r\n\tb"), L"\"a\\r\\n\\tb\"", L"line breaks and tabs");
    same(jsonString(L"\x01\x85"), L"\"\\u0001\\u0085\"", L"control characters are spelled out");
    same(jsonString(std::wstring(1, wchar_t(0xD83D))), L"\"\\ud83d\"", L"so is half a character");
    same(jsonString(L"\xD83D\xDE00 \u00E9"), L"\"\xD83D\xDE00 \u00E9\"", L"whole ones stay");
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(
        argc, argv, L"history_test",
        {{L"origins", L"what started a process", testOrigins},
         {L"command-lines", L"what can be read off a command line, and what cannot", testCommandLines},
         {L"entries", L"what \"disable what starts it\" would act on", testEntries},
         {L"lines", L"the lines of the history files", testLines},
         {L"hostile-lines", L"lines that nobody of ours has written", testHostileLines},
         {L"reader-limits", L"old records, and more of them than are wanted", testReaderLimits},
         {L"file-names", L"the names of the files", testFileNames},
         {L"folders", L"reading a folder", testReadingFolders},
         {L"writer", L"writing: how large, how long, and by whom", testWriter},
         {L"protection", L"which folders a copy with administrator rights believes", testFolderProtection},
         {L"recorder", L"kernel events: every start and end, parents, a reused process id", testRecorder},
         {L"reused-ids", L"process ids that are given away while events are still on their way", testReusedIds},
         {L"samples", L"samples only (no administrator rights): what is alive when a sample is taken", testSamples},
         {L"tracer", L"a kernel trace that is connected, but does not run", testTracer},
         {L"steps", L"a step at a time, on a computer that is made up", testSteps},
         {L"steps-to-disk", L"what is written when, and when files go", testStepsToDisk},
         {L"memory-limit", L"how much is kept in memory", testLimitsInMemory},
         {L"no-memory", L"running out of memory in the middle of a sample", testNoMemory, nullptr, 600},
         {L"threads", L"events, samples and questions at the same time", testManyThreads, nullptr, 600},
         {L"one-writer", L"two copies of the program on one folder", testOneWriter},
         {L"read-only", L"a second reader, and a history that is not to be written", testReadOnly},
         {L"long-runner", L"a process that outlives the files", testLongRunner},
         {L"mothers", L"programs that start others and leave", testMothers},
         {L"end-tree", L"what \"End the tree\" would end", testEndTree},
         {L"import", L"reading a recorded trace into the history", testImport},
         {L"text", L"search and export", testText},
         {L"fields", L"text on its way into CSV, JSON or a console", testFields}});
}
