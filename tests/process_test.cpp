// Tests for core/process and its parts: which program a typed command line names, what counts as a
// part of Windows, which process is whose parent, what the actions do - and what they refuse - and
// what the sampler says of a process that starts and ends.
//
// The processes that anything is done to are copies of this program, started here in the role of
// somebody who waits (see `wait` in wmain). Processes of Windows are only asked about.
#include "fake_process_list.h"
#include "harness.h"

#include "core/process_facts.h"
#include "core/rescue_console.h"

#include <set>

using namespace tests;
using action::IfCritical;

namespace {

u64 createdAt(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? fileTimeToU64(created) : 0;
}
ProcRef self() {
    return ProcRef(GetCurrentProcessId(), createdAt(GetCurrentProcess()));
}

// A process that does nothing until it is told to go, and then ends with this number.
class Waiting {
public:
    explicit Waiting(u32 exitCode = 0) {
        static std::atomic<int> serial{0};
        const std::wstring name = kPrefix + format(L"%lu_go_%d", GetCurrentProcessId(), ++serial),
                           ready = name + L"_ready";
        go_.reset(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
        const Handle isReady(CreateEventW(nullptr, TRUE, FALSE, ready.c_str()));
        if (!go_ || !isReady) abandon(L"no event: " + errorMessage(GetLastError()));
        process.start(exePath(), L"wait " + name + format(L" %u", exitCode));
        const HANDLE either[] = {isReady.get(), process.handle()};
        if (WaitForMultipleObjects(2, either, FALSE, 60000) != WAIT_OBJECT_0)
            abandon(format(L"the waiting process did not get ready (exit code %lu)", process.exitCode()));
    }
    void tell() { SetEvent(go_.get()); }
    bool go() {
        tell();
        return process.waitForEnd(60000);
    }
    Child process;

private:
    Handle go_;
};
int waitMain(const std::wstring& name, int exitCode) {
    const HANDLE go = OpenEventW(SYNCHRONIZE, FALSE, name.c_str()),
                 ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"_ready").c_str());
    if (!go || !ready) return 12;
    SetEvent(ready);
    WaitForSingleObject(go, 120000);
    return exitCode;
}

// The same environment variable, and the same current folder, once the case is over.
class Surroundings {
public:
    Surroundings() {
        wchar_t folder[MAX_PATH + 1] = L"";
        GetCurrentDirectoryW(_countof(folder), folder);
        folder_ = folder;
        path_ = expandEnv(L"%PATH%");
    }
    ~Surroundings() {
        SetCurrentDirectoryW(folder_.c_str());
        SetEnvironmentVariableW(L"PATH", path_.c_str());
    }
    Surroundings(const Surroundings&) = delete;
    Surroundings& operator=(const Surroundings&) = delete;

private:
    std::wstring folder_, path_;
};

// ---------------------------------------------------------------- what a typed command line names
void testCommands() {
    const Surroundings restore;
    const TempFolder folder(L"commands");
    const std::wstring dir = folder.path(), system = windowsDir() + L"\\System32\\";
    for (const wchar_t* sub : {L"\\My Tools", L"\\bin", L"\\here", L"\\here\\sub"})
        CreateDirectoryW((dir + sub).c_str(), nullptr);
    for (const wchar_t* file : {L"\\My.exe", L"\\My Tools\\x.exe", L"\\bin\\TaskWardenTest_onpath.exe",
                                L"\\here\\TaskWardenTest_here.exe", L"\\here\\sub\\y.exe"})
        writeFile(dir + file, "not a program");

    const auto names = [&](const std::wstring& typed, const std::wstring& file, const std::wstring& arguments,
                           bool administrator = false, const std::wstring& from = L"",
                           const std::source_location& at = std::source_location::current()) {
        CommandTarget t;
        const bool found = resolveCommand(typed, administrator, from, t);
        expect(found && equalsI(t.file, file) && t.arguments == arguments && !t.address,
               L"\"" + typed + L"\" names " + file, found ? t.file + L" | " + t.arguments : std::wstring(L"nothing"),
               at);
    };
    const auto nothing = [&](const std::wstring& typed, const wchar_t* what, bool administrator = false,
                             const std::wstring& from = L"",
                             const std::source_location& at = std::source_location::current()) {
        CommandTarget t;
        expect(!resolveCommand(typed, administrator, from, t), std::wstring(what) + L" names nothing", t.file, at);
    };
    // By name: a program of Windows, one of its consoles, with what follows.
    for (const bool administrator : {false, true}) {
        names(L"cmd", system + L"cmd.exe", L"", administrator);
        names(L"  CMD.EXE  ", system + L"cmd.exe", L"", administrator);
        names(L"cmd /k dir", system + L"cmd.exe", L"/k dir", administrator);
        names(L"services.msc", system + L"services.msc", L"", administrator);
    }
    // By path: quoted, or with blanks in it. The longest part that exists is meant.
    names(L"\"" + dir + L"\\My Tools\\x.exe\" -a \"b c\"", dir + L"\\My Tools\\x.exe", L"-a \"b c\"");
    names(dir + L"\\My Tools\\x.exe", dir + L"\\My Tools\\x.exe", L"");
    names(dir + L"\\My Tools\\x.exe /flag one", dir + L"\\My Tools\\x.exe", L"/flag one");
    names(dir + L"\\My Tools\\x /flag", dir + L"\\My Tools\\x.exe", L"/flag");
    names(dir + L"\\My -x", dir + L"\\My.exe", L"-x");
    nothing(dir + L"\\Not There\\x.exe", L"a path to nothing");
    nothing(L"\"" + dir + L"\\not there.exe\" -x", L"a quoted path to nothing");
    const std::wstring drive = windowsDir().substr(0, 2);
    names(drive, drive + L"\\", L"");   // the drive, not the folder that happens to be the current one there

    // What lies in the current folder, or beside this program, is not found by its name.
    SetCurrentDirectoryW((dir + L"\\here").c_str());
    SetEnvironmentVariableW(L"PATH", (L";.;sub;.\\sub; ;" + dir + L"\\bin;").c_str());
    nothing(L"TaskWardenTest_here", L"a program in the current folder");
    nothing(L"TaskWardenTest_here.exe", L"a program in the current folder, with its ending");
    nothing(L"y.exe", L"a program in a relative folder of the search path");
    nothing(baseName(exePath()), L"the program beside this one");
    nothing(L"sub\\y.exe", L"a relative path without a folder to start from");
    names(L"sub\\y.exe -1", dir + L"\\here\\sub\\y.exe", L"-1", false, dir + L"\\here");
    nothing(L"sub\\z.exe", L"a relative path to nothing", false, dir + L"\\here");
    // The search path is the user's to change: what is only there does not get administrator rights.
    names(L"TaskWardenTest_onpath --flag", dir + L"\\bin\\TaskWardenTest_onpath.exe", L"--flag");
    nothing(L"TaskWardenTest_onpath --flag", L"for an administrator, a program that is only on the search path", true);
    nothing(L"", L"nothing typed");
    nothing(L" \t ", L"blanks");
    nothing(L"\"\"", L"an empty pair of quotes");
    nothing(L"TaskWardenTest_no_such_program", L"a name that nothing has");

    for (const wchar_t* address :
         {L"https://a?b=c d", L"ms-settings:display", L"www.x.org", L"\\\\server", L"mailto:a@b", L"shell:startup"}) {
        CommandTarget t;
        expect(resolveCommand(address, false, L"", t) && t.address && t.file == address && t.arguments.empty(),
               std::wstring(address) + L" is an address, for the shell to open", t.file + L" | " + t.arguments);
    }
}

void testUrls() {
    const auto check = [](const wchar_t* text, const wchar_t* wanted,
                          const std::source_location& at = std::source_location::current()) {
        const std::wstring got = urlEncode(text);
        expect(got == wanted, std::wstring(L"\"") + text + L"\" as a part of an address", got, at);
    };
    check(L"", L"");
    check(L"abcXYZ019-_.~", L"abcXYZ019-_.~");
    check(L"a b", L"a+b");
    check(L"&%+\"#?/=", L"%26%25%2B%22%23%3F%2F%3D");
    check(L"\u00E9", L"%C3%A9");
    check(L"\u20AC", L"%E2%82%AC");
    check(L"\xD83D\xDE00", L"%F0%9F%98%80");
    check(L"\r\n", L"%0D%0A");
}

// ---------------------------------------------------------------- what is a part of Windows
void testWindowsFiles() {
    const std::wstring windows = windowsDir();
    for (const wchar_t* file :
         {L"\\explorer.exe", L"\\System32\\a.exe", L"\\system32\\wbem\\a.exe", L"\\SysWOW64\\a.exe"})
        expect(facts::isWindowsFile(windows + file), std::wstring(L"%SystemRoot%") + file + L" is a part of Windows");
    for (const wchar_t* file : {L".old\\System32\\a.exe", L"Foo\\a.exe", L"\\Temp\\a.exe", L"\\System32\\Tasks\\a.exe",
                                L"\\System32\\spool\\drivers\\color\\a.exe", L"\\Some Program\\a.exe"})
        expect(!facts::isWindowsFile(windows + file), std::wstring(L"%SystemRoot%") + file + L" is not");
    CHECK(!facts::isWindowsFile(L"") && !facts::isWindowsFile(L"explorer.exe") && !facts::isWindowsFile(windows));

    const std::wstring system = windows + L"\\System32\\";
    const facts::CoreProgram *security = facts::coreProgram(system + L"LSASS.EXE"),
                             *composer = facts::coreProgram(system + L"dwm.exe");
    CHECK(security && security->owner == facts::CoreProgram::Owner::System && security->vital != VitalFile::None);
    CHECK(composer && composer->owner == facts::CoreProgram::Owner::WindowManager &&
          composer->vital == VitalFile::None);
    CHECK(facts::coreProgram(toLower(system) + L"winlogon.exe") && facts::coreProgram(system + L"csrss.exe"));
    CHECK(!facts::coreProgram(system + L"x\\lsass.exe") && !facts::coreProgram(L"C:\\x\\lsass.exe") &&
          !facts::coreProgram(windows + L"\\lsass.exe") && !facts::coreProgram(L"lsass.exe") &&
          !facts::coreProgram(system + L"notepad.exe") && !facts::coreProgram(L""));

    // The processes that have no file: known by their name only where no program can have it.
    CHECK(facts::isKernelProcess(L"Registry", 0, L"") && facts::isKernelProcess(L"Registry", 0, L"Registry") &&
          facts::isKernelProcess(L"MemCompression", 0, L""));
    CHECK(!facts::isKernelProcess(L"Registry", 1, L"") &&
          !facts::isKernelProcess(L"Registry", 0, L"\\Device\\HarddiskVolume3\\x\\Registry") &&
          !facts::isKernelProcess(L"cmd.exe", 0, L"") && !facts::isKernelProcess(L"", 0, L""));
}

// The rule by itself, for everything it can be asked: v stands for "vital". Windows is believed when it
// answers. When it does not, the program file counts only together with the place, and not for somebody
// else's process. Against Windows' "not marked" there is one exception, for the program that ends the
// session and is not marked (winlogon.exe).
void testVitalRule() {
    const struct {
        const wchar_t* what;
        VitalMark mark;
        VitalFile file;
        const char* wanted;   // user not known, SYSTEM, somebody else: each in its place and not in it
    } rows[] = {
        {L"marked, any program", VitalMark::Marked, VitalFile::None, "vvvvvv"},
        {L"marked, one that Windows marks", VitalMark::Marked, VitalFile::Marked, "vvvvvv"},
        {L"marked, winlogon.exe", VitalMark::Marked, VitalFile::Unmarked, "vvvvvv"},
        {L"may not ask, any program", VitalMark::MayNotAsk, VitalFile::None, "------"},
        {L"may not ask, one that Windows marks", VitalMark::MayNotAsk, VitalFile::Marked, "v-v---"},
        {L"may not ask, winlogon.exe", VitalMark::MayNotAsk, VitalFile::Unmarked, "v-v---"},
        {L"not marked, any program", VitalMark::NotMarked, VitalFile::None, "------"},
        {L"not marked, one that Windows marks", VitalMark::NotMarked, VitalFile::Marked, "------"},
        {L"not marked, winlogon.exe", VitalMark::NotMarked, VitalFile::Unmarked, "v-v---"},
    };
    for (const auto& r : rows) {
        std::string got;
        for (const RunsAs user : {RunsAs::NotKnown, RunsAs::System, RunsAs::SomebodyElse})
            for (const bool inItsPlace : {true, false})
                got += isVitalProcess(r.mark, r.file, user, inItsPlace) ? 'v' : '-';
        expect(got == r.wanted, std::wstring(L"vital: ") + r.what, widen(got) + L", wanted " + widen(r.wanted));
    }
}

// Anybody can start one of the programs Windows cannot do without, and put another program into its memory
// before it runs. It is then a process of the user's, whatever its file, and has to be one that can be
// ended. This one is made from the real file and never runs an instruction; it is only asked about here,
// and ended through the handle it was made with.
void testVitalImpostor() {
    const std::wstring file = windowsDir() + L"\\System32\\lsass.exe";
    const facts::CoreProgram* program = facts::coreProgram(file);
    if (!CHECK(program && program->vital != VitalFile::None)) return;   // by its file it is one of them
    ChildOptions options;
    options.suspended = true;
    Child child;
    try {
        child.start(file, L"", options);
    } catch (const Abandoned& e) {
        return skip(L"lsass.exe started by a user", e.why);   // (a virus scanner may object to it)
    }
    Handle token;
    if (OpenProcessToken(child.handle(), TOKEN_QUERY, token.put()) &&
        facts::runsAs(UserOfToken(token.get())) == RunsAs::System)
        return skip(L"lsass.exe started by a user", L"this test runs as SYSTEM itself");
    CHECK(facts::vitalMark(child.handle()) == VitalMark::NotMarked);
    expect(!facts::isVital(child.pid()), L"lsass.exe, started by a user, is not vital");
    wchar_t said[256] = L"";
    const int code = rescueEnd(child.pid(), false, true, said, _countof(said));   // (a dry run)
    expect(code == kRescueEnded, L"nor for the rescue console", format(L"code %d: ", code) + said);
    Sampler sampler({.lookups = false});
    const auto snap = sampler.sample();
    const ProcRow* row = snap->find(child.pid());
    // (Where Windows protects its sign-in process, it gives that protection to every process made from the
    // file, this one included: protected then, as Windows says, and still not one the system depends on.)
    if (CHECK(row && row->ref() == child.ref()))
        expect(!(row->flags & PF_Critical) &&
                   (targetKind(*row) == TargetKind::Ordinary || targetKind(*row) == TargetKind::Protected),
               L"and in the list it is not one the system depends on",
               format(L"flags 0x%X, kind %d, path ", row->flags, static_cast<int>(targetKind(*row))) + row->id->path);
    CHECK(child.running());
}

// Where Windows does not answer, a process counts as vital only where and when no program of a user can run.
void testVital() {
    const std::wstring system = windowsDir() + L"\\System32\\";
    const facts::CoreProgram *logon = facts::coreProgram(system + L"winlogon.exe"),
                             *security = facts::coreProgram(system + L"lsass.exe");
    if (!CHECK(logon && security)) return;
    // Winlogon runs once in each session: the oldest of that name is the real one, wherever it stands in the
    // list. The security service runs in the session of the services, where a user's programs do not run.
    FakeList list;
    const size_t later = list.add(20, 1, L"winlogon.exe", 1, 500), first = list.add(10, 1, L"WINLOGON.EXE", 1, 400),
                 other = list.add(30, 1, L"winlogon.exe", 2, 450);
    const size_t real = list.add(40, 1, L"lsass.exe", 0, 100), impostor = list.add(50, 1, L"lsass.exe", 1, 100);
    const auto inPlace = [&](const facts::CoreProgram* program, size_t at, const wchar_t* image) {
        return facts::isInItsPlace(*program, list.walk(), list.entry(at), image);
    };
    CHECK(inPlace(logon, first, L"winlogon.exe") && !inPlace(logon, later, L"winlogon.exe") &&
          inPlace(logon, other, L"winlogon.exe"));
    CHECK(inPlace(security, real, L"lsass.exe") && !inPlace(security, impostor, L"lsass.exe"));

    // The real ones, as far as they may be asked about. None of them is touched.
    CHECK(facts::isVital(kPidSystem) && facts::isVital(kPidIdle) && !facts::isVital(GetCurrentProcessId()) &&
          !facts::isVital(kNoSuchPid));
    Sampler sampler({.lookups = false});
    const auto snap = sampler.sample();
    int looked = 0;
    for (const ProcRow& p : snap->procs) {
        for (const wchar_t* name : {L"csrss.exe", L"wininit.exe", L"winlogon.exe"})
            if (equalsI(p.id->name, name) && equalsI(p.id->path, windowsDir() + L"\\System32\\" + name)) {
                ++looked;
                expect(facts::isVital(p.pid()), std::wstring(name) + format(L" (%u) is vital", p.pid()));
            }
    }
    if (!looked) skip(L"the vital processes of this computer", L"the sampler shows none of them with its path");
    wchar_t said[256] = L"";
    // (a dry run, and of what is refused in any case)
    CHECK(rescueEnd(kPidSystem, false, true, said, _countof(said)) == kRescueVital && *said);
}

// ---------------------------------------------------------------- who is who
ProcRow rowOf(u32 pid, u32 parent, u64 created, const wchar_t* name = L"x.exe", u32 flags = 0) {
    auto id = std::make_shared<ProcIdentity>();
    id->pid = pid;
    id->ppid = parent;
    id->createTime = created;
    id->name = name;
    ProcRow row;
    row.flags = flags;
    row.id = std::move(id);
    return row;
}

void testParents() {
    Snapshot snap;
    snap.procs = {rowOf(4, 0, 1),    rowOf(10, 4, 100),  rowOf(11, 10, 200), rowOf(12, 99, 300), rowOf(13, 14, 400),
                  rowOf(14, 4, 500), rowOf(15, 16, 600), rowOf(16, 4, 600),  rowOf(17, 17, 700)};
    const auto parent = [&](u32 pid) {
        const ProcRow* p = snap.parentOf(*snap.find(pid));
        return p ? p->pid() : 0;
    };
    CHECK(parent(11) == 10 && parent(10) == 4);
    CHECK(parent(4) == 0);     // nobody made it
    CHECK(parent(12) == 0);    // it has gone
    CHECK(parent(13) == 0);    // its number has gone to a younger process
    CHECK(parent(15) == 16);   // created at the same moment: that can be
    CHECK(parent(17) == 0);    // its own number
    CHECK(!snap.find(5) && !snap.find(0) && !snap.find(18) && snap.find(17)->pid() == 17 && !Snapshot().find(4));

    // One number for a process and its creation time: the two are not simply added up.
    std::set<u64> seen;
    size_t made = 0;
    for (const u32 pid : {0u, 4u, 5u, 1000u, 1u << 20, (1u << 20) + 4, 0x7FFFFFFCu, 0xFFFFFFFCu})
        for (const u64 created : {u64(0), u64(1), u64(1) << 44, u64(2) << 44, u64(1) << 63, 134'000'000'000'000'000ull,
                                  134'000'000'000'000'000ull + (u64(1) << 44)}) {
            seen.insert(ProcRef(pid, created).hash());
            ++made;
        }
    expect(seen.size() == made, L"different processes have different keys",
           format(L"%zu keys for %zu", seen.size(), made));
}

void testTargets() {
    Snapshot snap;
    snap.procs = {rowOf(10, 0, 1, L"notepad.exe"), rowOf(11, 0, 1, L"Notepad.EXE"),
                  rowOf(12, 0, 1, L"note.exe"),    rowOf(13, 0, 1, L"7zFM.exe"),
                  rowOf(14, 0, 1, L"12"),          rowOf(kPidInterrupts, 0, 0, L"Interrupts", PF_Pseudo)};
    const auto found = [&](const wchar_t* typed) {
        std::wstring s;
        for (const ProcRow* p : resolveTargets(snap, typed))
            s += format(L"%u ", p->pid());
        return s;
    };
    CHECK(found(L"notepad") == L"10 11 " && found(L"NOTEPAD.exe") == L"10 11 " && found(L" notepad ") == L"10 11 ");
    CHECK(found(L"note*") == L"10 11 12 " && found(L"note") == L"12 " && found(L"no?e.exe") == L"12 ");
    CHECK(found(L"12") == L"12 ");   // digits are an id, also when something is called that
    CHECK(found(L"7zFM.exe") == L"13 " && found(L"7") == L"" && found(L"7z") == L"");
    CHECK(found(L"") == L"" && found(L"  ") == L"" && found(L"Interrupts") == L"" && found(L"4294967296") == L"" &&
          found(L"-1") == L"" && found(L"nobody") == L"");
}

void testSameProcess() {
    CHECK(isSameProcess(GetCurrentProcess(), self()) &&
          isSameProcess(GetCurrentProcess(), ProcRef::byNumber(GetCurrentProcessId())));
    ProcRef earlier = self();
    earlier.created -= 1;
    CHECK(!isSameProcess(GetCurrentProcess(), earlier));
    CHECK(self() == self() && !(earlier == self()));
}

// ---------------------------------------------------------------- starting, ending, changing
void testStart() {
    const TempFolder folder(L"start");
    const std::wstring missing = folder.file(L"missing.exe"), program = exePath();
    const auto start = [](const wchar_t* path, u32* pid = nullptr) {
        ProgramStart how;
        how.program = path;
        std::wstring command = L"\"" + std::wstring(path ? path : L"") + L"\" exit 0";
        how.commandLine = command.data();
        how.flags = CREATE_NO_WINDOW;
        DWORD started = 0;
        const DWORD err = startProgram(how, &started);
        if (pid) *pid = started;
        return err;
    };
    for (const wchar_t* path : {L"cmd.exe", L"sub\\x.exe", L".\\cmd.exe", L"\\Windows\\System32\\cmd.exe", L"C:cmd.exe",
                                L"", static_cast<const wchar_t*>(nullptr)})
        expect(start(path) == ERROR_BAD_PATHNAME, std::wstring(L"not a full path: ") + (path ? path : L"(none)"));
    CHECK(start(missing.c_str()) == ERROR_FILE_NOT_FOUND);
    u32 pid = 0;
    CHECK(start(program.c_str(), &pid) == ERROR_SUCCESS && pid != 0);   // (it ends at once)
}

void testActions() {
    // What must not be ended is not even opened.
    const ActionResult vital = action::terminate(ProcRef::byNumber(kPidSystem), IfCritical::Refuse);
    expect(vital.failure == ActionFailure::Critical && !vital.text.empty(), L"ending the system process is refused",
           vital.text);
    CHECK(action::suspend(ProcRef::byNumber(kPidSystem), IfCritical::Refuse).failure == ActionFailure::Critical);
    CHECK(action::suspend(self(), IfCritical::GoAhead).failure == ActionFailure::Self);

    Waiting one;
    ProcRef earlier = one.process.ref();
    earlier.created -= 1;
    const ActionResult gone = action::terminate(earlier, IfCritical::Refuse);
    expect(gone.failure == ActionFailure::Gone && !gone.text.empty() && one.process.running(),
           L"the process that had this number before has gone; the one that has it now is left alone", gone.text);
    CHECK(action::terminate(ProcRef::byNumber(kNoSuchPid), IfCritical::Refuse).failure == ActionFailure::Gone);
    CHECK(action::setPriority(earlier, IDLE_PRIORITY_CLASS).failure == ActionFailure::Gone);
    CHECK(action::setPriority(one.process.ref(), BELOW_NORMAL_PRIORITY_CLASS).ok() &&
          GetPriorityClass(one.process.handle()) == BELOW_NORMAL_PRIORITY_CLASS);

    // Suspended, it does not go when it is told to; resumed, it does.
    Waiting two(7);
    CHECK(action::suspend(two.process.ref(), IfCritical::Refuse).ok());
    two.tell();
    CHECK(!two.process.waitForEnd(300));
    CHECK(action::resume(two.process.ref()).ok() && two.process.waitForEnd(60000) && two.process.exitCode() == 7);

    CHECK(action::terminate(one.process.ref(), IfCritical::Refuse, 42).ok() && one.process.waitForEnd(60000) &&
          one.process.exitCode() == 42);

    // Several as one, with one among them that is another process by now.
    Waiting a, b, c;
    ProcRef stale = c.process.ref();
    stale.created -= 1;
    std::vector<ActionResult> results;
    const int ended = action::terminateAll({a.process.ref(), stale, b.process.ref()}, IfCritical::Refuse, &results);
    expect(ended == 2 && results.size() == 3 && results[0].ok() && results[1].failure == ActionFailure::Gone &&
               results[2].ok(),
           L"two of three are ended, and the third is said to have gone", format(L"%d ended", ended));
    CHECK(a.process.waitForEnd(60000) && b.process.waitForEnd(60000) && c.process.running());
}

int filesIn(const std::wstring& folder, const wchar_t* pattern) {
    int n = 0;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((folder + L"\\" + pattern).c_str(), &fd);
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileW(find, &fd))
        n += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    return n;
}

void testDumps() {
    const TempFolder folder(L"dumps");
    const std::wstring file = folder.file(L"one.dmp");
    std::wstring noted = L"stale";
    const ActionResult own = action::writeDump(self(), file, false, &noted);
    expect(own.failure == ActionFailure::Self && !own.text.empty() && noted.empty() && !fileExists(file),
           L"no dump of this program itself", own.text);

    Waiting child;
    const ActionResult written = action::writeDump(child.process.ref(), file, false);
    if (!expect(written.ok() && fileExists(file), L"a dump is written", written.text)) return;
    const std::vector<u8> dump = readFile(file);
    CHECK(dump.size() > 1000 && !memcmp(dump.data(), "MDMP", 4) && child.process.running());

    // A dump that does not come about leaves the file that was there, and nothing else.
    ProcRef earlier = child.process.ref();
    earlier.created -= 1;
    writeFile(file, "an older dump");
    CHECK(action::writeDump(earlier, file, false).failure == ActionFailure::Gone);
    {
        // it cannot be replaced
        const Handle held(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        const ActionResult r = action::writeDump(child.process.ref(), file, false);
        expect(held && !r.ok() && !r.text.empty(), L"a file that is in use is not replaced", r.text);
    }
    const std::vector<u8> after = readFile(file);
    CHECK(std::string(after.begin(), after.end()) == "an older dump");
    CHECK(!action::writeDump(child.process.ref(), folder.path() + L"\\no such folder\\x.dmp", false).ok());
    expect(filesIn(folder.path(), L"*") == 1, L"nothing is left of the dumps that failed",
           format(L"%d files", filesIn(folder.path(), L"*")));
}

// ---------------------------------------------------------------- the sampler
void testSampler() {
    Sampler sampler({.lookups = false});
    Waiting child(259);   // the number that Windows gives for "still running"
    const auto first = sampler.sample();
    if (!expect(first && first->valid, L"the processes of the computer can be sampled")) return;
    CHECK(std::is_sorted(first->procs.begin(), first->procs.end(),
                         [](const ProcRow& a, const ProcRow& b) { return a.pid() < b.pid(); }) &&
          first->exited.empty());
    const ProcRow *me = first->find(GetCurrentProcessId()), *it = first->find(child.process.pid());
    if (!CHECK(me && it)) return;
    CHECK(me->ref() == self() && equalsI(me->id->path, exePath()) && equalsI(me->id->name, baseName(exePath())) &&
          me->threads > 0 && me->workingSet > 0);
    CHECK(it->ref() == child.process.ref() && first->parentOf(*it) == me && containsI(it->id->commandLine, L" wait ") &&
          !(it->flags & PF_Critical) && targetKind(*it) == TargetKind::Ordinary);
    CHECK(targetKind(*me) == TargetKind::Self);
    const ProcRow* system = first->find(kPidSystem);
    CHECK(system && system->id->name == systemProcessName(kPidSystem) && targetKind(*system) == TargetKind::Critical);

    CHECK(child.go());
    const auto second = sampler.sample();
    const auto gone = std::find_if(second->exited.begin(), second->exited.end(),
                                   [&](const ProcRow& r) { return r.ref() == child.process.ref(); });
    CHECK(!second->find(child.process.pid()) || !(second->find(child.process.pid())->ref() == child.process.ref()));
    expect(gone != second->exited.end() && gone->hasExitCode && gone->exitCode == 259,
           L"a process that ends with 259 is reported as ended, with that code",
           gone == second->exited.end() ? L"not reported" : format(L"exit code %u", gone->exitCode));
    const auto third = sampler.sample();
    // once
    CHECK(std::none_of(third->exited.begin(), third->exited.end(),
                       [&](const ProcRow& r) { return r.ref() == child.process.ref(); }));
    CHECK(third->seq > second->seq && second->seq > first->seq && third->monotonic >= second->monotonic);

    // Rates mean nothing over a few milliseconds: such a sample repeats the ones before it. The first of the
    // two is given the time to have rates of its own; otherwise it repeats older ones, and the second, which
    // comes later still, may be the one that has new ones. (With a virus scanner looking at every process that
    // is opened, a sample takes long enough for that.)
    bool checked = false;
    for (int attempt = 0; attempt < 20 && !checked; ++attempt) {
        Sleep(150);
        const auto a = sampler.sample(), b = sampler.sample();
        const ProcRow *before = a->find(GetCurrentProcessId()), *after = b->find(GetCurrentProcessId());
        checked = before && after && b->monotonic - a->monotonic < 0.08;
        if (checked)
            CHECK(before->cpu == after->cpu && before->ioReadRate == after->ioReadRate &&
                  before->pageFaultsPerSec == after->pageFaultsPerSec);
    }
    if (!checked) skip(L"two samples at once", L"this computer is too busy to take them within 80 ms");
    for (const ProcRow& p : third->procs)
        if (!(p.cpu >= 0 && p.cpu <= 100 && p.ioReadRate >= 0 && p.ioWriteRate >= 0))
            return void(
                expect(false, L"no rate is negative or more than everything", p.id->name + format(L": %g %%", p.cpu)));
    CHECK(third->sys.cpu.usage >= 0 && third->sys.cpu.usage <= 100 && third->sys.mem.total > 0 &&
          third->sys.mem.used <= third->sys.mem.total && !third->sys.cpu.coreUsage.empty());
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && !wcscmp(argv[1], L"wait")) return waitMain(argv[2], _wtoi(argv[3]));
    if (argc == 3 && !wcscmp(argv[1], L"exit")) return _wtoi(argv[2]);
    return runCases(argc, argv, L"process_test",
                    {{L"commands", L"which program a typed command line names", testCommands},
                     {L"urls", L"text as a part of a web address", testUrls},
                     {L"windows-files", L"which programs are a part of Windows", testWindowsFiles},
                     {L"vital-rule", L"the rule for what Windows cannot do without, for every input", testVitalRule},
                     {L"vital", L"which processes Windows cannot do without", testVital},
                     {L"vital-impostor", L"such a program, started by a user", testVitalImpostor},
                     {L"parents", L"parents, and numbers that stand for processes", testParents},
                     {L"targets", L"which processes a typed name or number means", testTargets},
                     {L"same", L"the same process or another with its number", testSameProcess},
                     {L"start", L"starting a program by its full path", testStart},
                     {L"actions", L"ending, suspending, priority; and what is refused", testActions},
                     {L"dumps", L"memory dumps", testDumps},
                     {L"sampler", L"what the sampler says of a process that starts and ends", testSampler}});
}
