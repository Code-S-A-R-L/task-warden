// Tests for the parts of the window program that have no window: its command line, its settings, where its
// window goes, what is typed for a file, the histories its graphs are drawn from, and its threads for work
// that may block.
//
// The settings are those of a folder of the test's own; the user's are neither read nor written.
#include "harness.h"

#include "app/args.h"
#include "app/dialogs.h"
#include "app/lane.h"
#include "app/mainwindow_placement.h"
#include "app/settings.h"
#include "hooks/app_args.h"
#include "views/options.h"
#include "views/series.h"

#include <shellapi.h>

using namespace tests;
using namespace app;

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

// ---------------------------------------------------------------- the command line
// As the program that is handed out reads it, and as a program made for tests does.
Args parse(std::initializer_list<const wchar_t*> arguments, MoreSwitches* more = nullptr) {
    return parseArgs(std::span<const wchar_t* const>(arguments.begin(), arguments.size()), more);
}

void testStandIn() {
    // Windows started us in place of Task Manager: nothing behind the marker is read, whoever wrote it.
    app::hooks::TestSwitches known(false);
    for (const wchar_t* first : {standInMarker(), L"C:\\Windows\\System32\\Taskmgr.exe", L"taskmgr.exe"}) {
        for (MoreSwitches* more : {static_cast<MoreSwitches*>(nullptr), static_cast<MoreSwitches*>(&known)}) {
            const Args a =
                parse({first, L"--install", L"--taskmgr", L"on", L"--sandbox", L"C:\\x", L"--page", L"Events"}, more);
            const bool nothingRead =
                !a.machine.asked() && a.refusal.empty() && a.problem.empty() && a.window.page.empty();
            expect(a.standsIn && a.window.summon && nothingRead && known.args().sandbox.empty() &&
                       a.relaunchArgs == L"--summon",
                   std::wstring(L"started as Task Manager: ") + first, a.relaunchArgs);
        }
    }
    CHECK(!parse({L"--summon"}).standsIn);
    const Args other = parse({L"C:\\x\\nottaskmgr.exe", L"--page", L"Events"});
    CHECK(!other.window.summon && other.window.page == L"Events");
    CHECK(!parse({L"--page", standInMarker()}).window.summon);   // only in front, where Windows puts it
}

void testSwitches() {
    CHECK(parse({}).problem.empty() && parse({}).relaunchArgs.empty() && !parse({}).machine.asked());
    // left over from whatever started us
    CHECK(parse({L"something", L"C:\\a file.txt", L"-"}).refusal.empty() && parse({L"something"}).problem.empty());
    {
        const Args a = parse({L"--page", L"--hidden"});
        expect(!a.problem.empty() && a.window.hidden && a.window.page.empty(),
               L"a value that is missing is said to be missing, and the next switch still counts", a.problem);
    }
    CHECK(!parse({L"--page"}).problem.empty());
    CHECK(parse({L"--filter", L"-svchost"}).window.filter == L"-svchost");   // a dash in front does not make a switch
    CHECK(parse({L"--details"}).window.details == std::optional<std::wstring>(L"") &&
          parse({L"--details", L"Handles"}).window.details == std::optional<std::wstring>(L"Handles") &&
          !parse({}).window.details);
    CHECK(parse({L"--mode", L"tree"}).window.mode == L"tree" && !parse({L"--mode", L"forest"}).problem.empty());
    CHECK(parse({L"--recover", L"3"}).internal.recover == RecoveryRung::Console &&
          !parse({L"--recover", L"4"}).problem.empty() && !parse({L"--recover", L"-1"}).problem.empty());
    CHECK(parse({L"--after", L"1234"}).internal.afterPid == 1234 && !parse({L"--after", L"12x"}).problem.empty());

    // What changes the machine: one thing at a time, and nothing half said.
    CHECK(parse({L"--install"}).machine.install && parse({L"--install"}).problem.empty());
    CHECK(!parse({L"--install", L"--uninstall"}).problem.empty() &&
          !parse({L"--install", L"--boot-capture", L"on"}).problem.empty());
    CHECK(!parse({L"--taskmgr-only"}).problem.empty() && !parse({L"--taskmgr", L"on"}).problem.empty());
    {
        const Args a = parse({L"--taskmgr-only", L"--taskmgr", L"enable"});
        CHECK(!a.problem.empty() && !a.machine.taskmgr);
        const Args off = parse({L"--taskmgr-only", L"--taskmgr", L"OFF"});
        CHECK(off.problem.empty() && off.machine.taskmgrOnly && off.machine.taskmgr == TaskMgrChoice::Off);
        const Args capture = parse({L"--boot-capture", L"on"});
        CHECK(capture.problem.empty() && capture.machine.bootCapture == true);
    }
}

// A switch that the program does not know: nothing at all is done, whatever else is on the command line.
void testUnknownSwitches() {
    for (const wchar_t* unknown : {L"--no-such-switch", L"--Install", L"-install", L"/install", L"/?", L"--"}) {
        const Args a = parse({L"--install", unknown, L"C:\\x", L"--report-pipe", L"p"});
        expect(containsI(a.refusal, unknown), std::wstring(L"refused, and named: ") + unknown, a.refusal);
        CHECK(a.machine.install && a.machine.reportPipe == L"p");   // (whom to tell is still read)
    }
    const Args longOne = parse({(L"--" + std::wstring(5000, L'x')).c_str()});
    CHECK(!longOne.refusal.empty() && longOne.refusal.size() < 300);
    // Every switch of the tests is one of these for the program that is handed out ...
    const std::vector<std::wstring> names = app::hooks::testSwitchNames();
    CHECK(names.size() > 20);
    for (const std::wstring& name : names)
        expect(!parse({name.c_str(), L"1"}).refusal.empty(), L"not known to the program that is handed out: " + name);
}

// ... and is taken by a program made for them, unless that has administrator rights.
void testTestSwitches() {
    using app::hooks::TestArgs;
    using app::hooks::TestSwitches;
    const auto read = [](std::initializer_list<const wchar_t*> arguments, Args* all = nullptr) {
        TestSwitches known(false);
        const Args a = parse(arguments, &known);
        if (all) *all = a;
        return known.args();
    };
    for (const std::wstring& name : app::hooks::testSwitchNames()) {
        TestSwitches trusted(false), elevated(true);
        CHECK(parse({name.c_str(), L"1"}, &trusted).refusal.empty());
        const Args a = parse({L"--install", name.c_str(), L"1", L"--report-pipe", L"p"}, &elevated);
        expect(containsI(a.refusal, name) && a.machine.reportPipe == L"p",
               L"refused with administrator rights: " + name, a.refusal);
    }
    {
        TestSwitches elevated(true);
        (void)parse({L"--sandbox", L"C:\\x", L"--log", L"C:\\y"}, &elevated);
        CHECK(elevated.args().sandbox.empty() && elevated.args().log.empty());
        Args a;
        CHECK(read({L"--sandbox", L"C:\\x"}, &a).sandbox == L"C:\\x" && a.relaunchArgs == L"--sandbox C:\\x");
        (void)read({L"--debug-crash", L"ui", L"--debug-crash-keep", L"ui"}, &a);
        CHECK(a.relaunchArgs == L"--debug-crash-keep ui");   // (the other one is meant once)
    }
    const TestArgs sized = read({L"--size", L"1240x800", L"--scale", L"1.5"});
    CHECK(sized.width == 1240 && sized.height == 800 && sized.scale == 1.5f);
    for (const wchar_t* size : {L"1x1", L"1240", L"x", L"1240x", L"99999x800", L"-1240x800", L""}) {
        Args a;
        (void)read({L"--size", size}, &a);
        expect(!a.problem.empty(), std::wstring(L"no size of a window: \"") + size + L"\"", a.problem);
    }
    const TestArgs failing = read({L"--debug-fail", L"gdi,dll:x.dll"});
    CHECK(failing.fail.size() == 2 && failing.fails(L"GDI") && !failing.fails(L"edit"));
    for (const wchar_t* what : {L"gdi,nonsense", L"dll:"}) {
        Args a;
        (void)read({L"--debug-fail", what}, &a);
        expect(!a.problem.empty(), std::wstring(L"nothing that can fail: ") + what, a.problem);
    }
    const std::wstring log = read({L"--log", L"some file.txt"}).log;
    CHECK(log == fullPath(L"some file.txt") && log.size() > 13);   // as it was meant where the program was started
}

void testRelaunch() {
    // What a copy that takes over gets: everything but what was meant once.
    const Args a = parse({L"--page", L"My page", L"--reset-settings", L"--hidden", L"--recover", L"1", L"--after",
                          L"1234", L"--safe-mode", L"--install", L"--details", L"--summon"});
    expect(a.relaunchArgs == L"--page \"My page\" --safe-mode --details --summon",
           L"the command line of the copy that takes over", a.relaunchArgs);
    // Read back, it says the same.
    const Args values = parse({L"--filter", L"a \"b\" \\", L"--select", L"C:\\x y\\"});
    int n = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(
        CommandLineToArgvW((L"x.exe " + values.relaunchArgs).c_str(), &n), &LocalFree);
    if (!CHECK(argv && n > 1)) return;
    const Args again = parseArgs(std::span<const wchar_t* const>(argv.get() + 1, static_cast<size_t>(n - 1)));
    expect(again.window.filter == values.window.filter && again.window.select == values.window.select &&
               again.relaunchArgs == values.relaunchArgs,
           L"read back, it means the same", again.relaunchArgs);
}

void testQuoting() {
    const std::vector<std::wstring> arguments = {L"plain",       L"a b",
                                                 L"a\\",         L"C:\\Program Files\\",
                                                 L"a\\\"b",      L"\\\\srv\\x y\\",
                                                 L"\"\"",        L"",
                                                 L"\\",          L"\\\\",
                                                 L"\"",          L"tab\there",
                                                 L"a\\\\\"",     L"\\\\\\ x\\\\\\",
                                                 L"--x=\"y z\"", L"\u00E9\u4E2D \xD83D\xDE00",
                                                 L"line\nbreak"};
    std::wstring line = L"x.exe";
    for (const std::wstring& a : arguments)
        line += L" " + quoteArg(a);
    int n = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(CommandLineToArgvW(line.c_str(), &n), &LocalFree);
    if (!expect(argv && static_cast<size_t>(n) == arguments.size() + 1, L"every argument is read back as one",
                format(L"%d of %zu", n - 1, arguments.size())))
        return;
    for (size_t i = 0; i < arguments.size(); ++i)
        expect(arguments[i] == argv.get()[i + 1], L"written and read back: " + quoteArg(arguments[i]),
               argv.get()[i + 1]);
}

// A process id on the command line goes by the rule for ids that are typed (core/process.h).
void testProcessIds() {
    CHECK(pidTyped(L"1234") == 1234u && pidTyped(L"0") == 0u && pidTyped(L"4294967295") == 0xFFFFFFFFu);
    for (const wchar_t* text : {L"7zFM.exe", L"1password", L"", L"4294967296", L"99999999999999999999", L"-1", L"+1",
                                L" 1", L"0x10", L"\u0661"}) {
        expect(!pidTyped(text), std::wstring(L"not a process id: \"") + text + L"\"");
        const Args a = parse({L"--after", text});
        expect(!a.problem.empty() && !a.internal.afterPid, std::wstring(L"nor behind --after: \"") + text + L"\"",
               a.problem);
    }
    // Zeros in front do not count, however many there are.
    CHECK(pidTyped(L"00000001234") == 1234u && pidTyped(std::wstring(100, L'0') + L"7") == 7u);
    CHECK(!pidTyped(L"0000000000004294967296"));
    const Args after = parse({L"--after", L"00000001234"});
    CHECK(after.problem.empty() && after.internal.afterPid == 1234);
}

// ---------------------------------------------------------------- the place of the window
void testPlacement() {
    const auto reads = [](const std::wstring& text, const RECT& normal, bool maximized) {
        const std::optional<SavedPlacement> p = readPlacement(text);
        return p && EqualRect(&p->normal, &normal) && p->maximized == maximized;
    };
    CHECK(reads(L"100,50,1300,850,0", RECT{100, 50, 1300, 850}, false));
    CHECK(reads(L"-1920,-8,-20,1032,1", RECT{-1920, -8, -20, 1032}, true));
    CHECK(reads(L"0,0,400,300,0", RECT{0, 0, 400, 300}, false));   // the smallest there is
    CHECK(reads(L"-32767,-32767,32767,32767,0", RECT{-32767, -32767, 32767, 32767}, false));
    CHECK(reads(L"100,50,1300,850,0,77", RECT{100, 50, 1300, 850}, false));   // a sixth number is not looked at
    for (const wchar_t* none : {                                              // not five numbers
                                L"", L"nonsense", L"100", L"100,50,1300,850", L"100,50,1300,850,", L"100,50,1300,850,x",
                                L"100;50;1300;850;0", L"a,50,1300,850,0",
                                // too small, or inside out
                                L"0,0,399,300,0", L"0,0,400,299,0", L"1300,850,100,50,0", L"0,0,0,0,0",
                                // where no window can be
                                L"0,0,32768,800,0", L"-32768,0,800,800,0", L"0,-32768,800,800,0", L"0,0,800,40000,0",
                                L"0,0,99999999999999999999999,800,0"})
        expect(!readPlacement(none), std::wstring(L"no place for a window: \"") + none + L"\"");

    const SavedPlacement plain{RECT{100, 50, 1300, 850}, false}, maximized{RECT{-1920, 10, -700, 700}, true};
    CHECK(placementText(plain) == L"100,50,1300,850,0" && placementText(maximized) == L"-1920,10,-700,700,1");
    CHECK(reads(placementText(plain), plain.normal, false) && reads(placementText(maximized), maximized.normal, true));
}

// ---------------------------------------------------------------- the name of a file, typed
void testPaths() {
    for (const wchar_t* full : {L"C:\\x", L"c:/x", L"C:\\", L"\\\\server\\share\\x"})
        expect(hasFolder(full), std::wstring(L"says where it is: ") + full);
    for (const wchar_t* open :
         {L"", L"x", L"x\\y", L"..\\x", L"C:x", L"C:", L"\\x", L"/x", L"a:b", L"1:\\x", L"ab:\\x"})
        expect(!hasFolder(open), std::wstring(L"does not say where it is: \"") + open + L"\"");

    // What is typed, and what becomes of it in the folder D:\files. (Only names: no disk is looked at.)
    const std::pair<const wchar_t*, const wchar_t*> cases[] = {
        {L"C:\\x\\report.txt", L"C:\\x\\report.txt"},
        {L"C:/x/report.txt", L"C:\\x\\report.txt"},
        {L"C:\\x\\..\\report.txt", L"C:\\report.txt"},
        {L"\\\\server\\share\\x.txt", L"\\\\server\\share\\x.txt"},
        {L"report.txt", L"D:\\files\\report.txt"},
        {L"below\\report.txt", L"D:\\files\\below\\report.txt"},
        // What would depend on a current folder or drive is no path, and neither is another stream of a file.
        {L"C:x", L""},
        {L"\\x", L""},
        {L"/x", L""},
        {L"a:b", L""},
        {L"report.txt:hidden", L""},
        {L"", L""}};
    for (const auto& [typed, wanted] : cases) {
        const std::wstring path = pathTyped(typed, L"D:\\files");
        expect(path == wanted, std::wstring(L"typed: \"") + typed + L"\"", path);
    }
    // No folder was found for a plain name.
    CHECK(pathTyped(L"report.txt", L"").empty() && pathTyped(L"C:\\report.txt", L"") == L"C:\\report.txt");
}

// ---------------------------------------------------------------- the settings
// Those of this program. (Made on the thread that uses them, and not before setAppDataRoot: see wmain.)
Settings& settings() {
    static Settings s;
    return s;
}
std::wstring settingsFile() {
    const std::wstring path = settings().path();
    if (!containsI(path, kPrefix)) abandon(L"these would be somebody's settings: " + path);   // (never the user's)
    return path;
}
std::string textOf(const std::wstring& path) {
    if (!fileExists(path)) return "(not there)";
    const std::vector<u8> bytes = readFile(path);
    return std::string(bytes.begin(), bytes.end());
}
// The settings as a copy finds them that starts with this file.
Settings& startWith(const std::string& bytes) {
    writeFile(settingsFile(), bytes);
    Settings& s = settings();
    s.setReadOnly(false);
    s.load();
    return s;
}

void testReading() {
    const Settings& s =
        startWith("a=1\r\n  b = two words \r\nc=\"  spaces  "
                  "\"\r\nd=\"\ne=\"\"\n=x\nnovalue\n#f=1\ng=a=b\nh=x\ty\ni=\"in \"quotes\" too\"\nlast=\xC3\xA9");
    CHECK(s.str(L"a") == L"1" && s.str(L"b") == L"two words" && s.str(L"c") == L"  spaces  " && s.str(L"d") == L"\"" &&
          s.str(L"e", L"default").empty());
    CHECK(s.str(L"") == L"" && s.str(L"novalue", L"default") == L"default" && s.str(L"f", L"default") == L"default" &&
          s.str(L"#f", L"default") == L"default");
    CHECK(s.str(L"g") == L"a=b" && s.str(L"h") == L"x\ty" && s.str(L"i") == L"in \"quotes\" too" &&
          s.str(L"last") == L"\u00E9");

    startWith("n1=12abc\nn2=99999999999\nn3=-5\nn4= 7 "
              "\nn5=\nn6=0x10\nn7=2147483647\nn8=1.5\nrefreshMs=99999\ntheme=-3\nhistoryDays=nonsense\n");
    CHECK(s.num(L"n1", 42) == 42 && s.num(L"n2", 42) == 42 && s.num(L"n3", 42) == -5 && s.num(L"n4", 42) == 7 &&
          s.num(L"n5", 42) == 42 && s.num(L"n6", 42) == 42 && s.num(L"n7", 42) == 2147483647 && s.num(L"n8", 42) == 42);
    CHECK(s.num(L"n3", 42, 0, 10) == 0 && s.num(L"n7", 42, 0, 10) == 10 && s.num(L"missing", 42, 0, 100) == 42);
    CHECK(s.get(setting::refreshMs) == setting::refreshMs.max && s.get(setting::theme) == setting::theme.min &&
          s.get(setting::historyDays) == setting::historyDays.def);

    // The zoom: a percentage within its limits, which the options take from the file.
    Options options;
    startWith("zoom=125\n");
    options.load(s);
    CHECK(s.get(setting::zoom) == 125 && options.zoomPercent == 125);
    startWith("zoom=5\n");
    options.load(s);
    CHECK(s.get(setting::zoom) == setting::zoom.min && options.zoomPercent == setting::zoom.min);
    startWith("zoom=100000\n");
    CHECK(s.get(setting::zoom) == setting::zoom.max);
    startWith("zoom=large\n");
    options.load(s);
    CHECK(s.get(setting::zoom) == 100 && options.zoomPercent == 100);

    // As other editors store it.
    const std::wstring wide = L"\xFEFF"
                              L"page=Events \u00E9\r\n";
    startWith(std::string(reinterpret_cast<const char*>(wide.data()), wide.size() * sizeof(wchar_t)));
    CHECK(s.str(L"page") == L"Events \u00E9");
    startWith("\xEF\xBB\xBFpage=History\n");
    CHECK(s.str(L"page") == L"History");

    // Far too much of everything.
    std::string many;
    for (int i = 0; i < 10000; ++i)
        many += "key" + std::to_string(i) + "=1\n";
    startWith("first=1\n" + std::string(1000, 'k') + "=1\nlong=" + std::string(300 * 1024, 'v') + "\n" + many);
    CHECK(s.str(L"first") == L"1" && s.str(L"long", L"-") == L"-" && s.str(std::wstring(1000, L'k'), L"-") == L"-" &&
          s.str(L"key0") == L"1" && s.str(L"key9999", L"-") == L"-");

    DeleteFileW(settingsFile().c_str());
    CHECK(settings().load() == Settings::Loaded::Nothing && s.str(L"first", L"-") == L"-");
}

void testUnreadable() {
    // A file that cannot be read is neither believed nor written over.
    Settings& s = startWith("page=Events\n");
    {
        const Handle held(CreateFileW(settingsFile().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(held && s.load() == Settings::Loaded::Unreadable && !s.loadProblem().empty() &&
              s.str(L"page", L"-") == L"-");
        s.set(L"page", L"History");
        s.save();
        CHECK(s.flush(5000));   // (there is nothing it would write)
    }
    CHECK(textOf(settingsFile()) == "page=Events\n");
    startWith(std::string("\xFE\xFF\0p\0=\0"
                          "1",
                          8));
    CHECK(s.load() == Settings::Loaded::Unreadable && !s.loadProblem().empty());
    s.setReadOnly(false);
}

void testWriting() {
    Settings& s = startWith("# written by hand\r\nkept = yes\r\n");
    // A setting at its default that was never in the file stays out of it.
    s.set(setting::theme, setting::theme.def);
    s.set(L"kept", L"yes");
    CHECK(!s.dirty());
    s.set(setting::theme, 2);
    s.set(L"spaces", L"  at both ends ");
    s.set(L"quoted", L"\"x\"");
    s.set(L"tab", L"a\tb");
    s.set(L"lines", L"one\r\ntwo=\n#three");
    s.set(L"empty", L"");
    s.set(L"foreign", L"\u4E2D\u6587 \xD83D\xDE00");
    s.set(L"gone", L"1");
    s.remove(L"gone");
    CHECK(s.dirty() && s.flush(20000) && !s.dirty());
    CHECK(s.load() == Settings::Loaded::Yes);
    CHECK(s.str(L"kept") == L"yes" && s.get(setting::theme) == 2 && s.str(L"spaces") == L"  at both ends " &&
          s.str(L"quoted") == L"\"x\"" && s.str(L"tab") == L"a\tb");
    CHECK(s.str(L"lines") == L"one  two= #three" && s.str(L"empty", L"-").empty() &&
          s.str(L"foreign") == L"\u4E2D\u6587 \xD83D\xDE00" && s.str(L"gone", L"-") == L"-");
    // Back at its default it is written, because the file has it.
    s.set(setting::theme, setting::theme.def);
    CHECK(s.dirty() && s.flush(20000) && s.load() == Settings::Loaded::Yes &&
          s.str(L"theme", L"-") == std::to_wstring(setting::theme.def));

    // Another copy of the program changes another setting, and this one does not know of it.
    Child other;
    other.start(exePath(), L"change-setting \"" + dirName(dirName(settingsFile())) + L"\" theirs 5");
    if (!CHECK(other.waitForEnd(60000) && other.exitCode() == 0)) return;
    CHECK(s.str(L"theirs", L"-") == L"-");
    s.set(L"ours", L"6");
    CHECK(s.flush(20000) && s.load() == Settings::Loaded::Yes && s.str(L"theirs") == L"5" && s.str(L"ours") == L"6" &&
          s.str(L"kept") == L"yes");

    // No other file is left beside it.
    int files = 0;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((dirName(settingsFile()) + L"\\*").c_str(), &fd);
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileW(find, &fd))
        files += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    expect(files == 1, L"only the settings themselves are in the folder", format(L"%d files", files));
}

void testWritingFails() {
    static std::atomic<int> told{0};
    Settings& s = startWith("page=Events\n");
    s.setProblemHandler([](const std::wstring& what) {
        if (!what.empty()) ++told;
    });
    {   // somebody keeps the file open, so that it can be read but not replaced
        const Handle held(
            CreateFileW(settingsFile().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        s.set(L"page", L"History");
        CHECK(held && !s.flush(20000) && told == 1 && textOf(settingsFile()) == "page=Events\n");
    }
    s.set(L"more", L"1");
    CHECK(s.flush(20000));   // what could not be written then is written now
    CHECK(s.load() == Settings::Loaded::Yes && s.str(L"page") == L"History" && s.str(L"more") == L"1" && told == 1);

    // A link in the place of the file: somebody keeps it elsewhere. Neither the link nor what it leads to is touched.
    const TempFolder elsewhere(L"elsewhere");
    const std::wstring real = elsewhere.file(L"their settings.ini"), file = settingsFile();
    writeFile(real, "page=Events\n");
    DeleteFileW(file.c_str());
    if (CreateSymbolicLinkW(file.c_str(), real.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        s.load();
        s.setReadOnly(false);
        s.set(L"page", L"Services");
        CHECK(!s.flush(20000) && textOf(real) == "page=Events\n" &&
              (GetFileAttributesW(file.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
        DeleteFileW(file.c_str());
    } else {
        skip(L"settings that are a link", L"this user may not make links (" + errorMessage(GetLastError()) + L")");
    }

    // Set aside, everything has its default again, and the old ones are still to be had.
    startWith("page=Events\n");
    CHECK(s.setAside().empty() && s.str(L"page", L"-") == L"-" && !fileExists(settingsFile()) &&
          textOf(dirName(settingsFile()) + L"\\" + Settings::backupName()) == "page=Events\n");
    CHECK(s.setAside().empty());   // twice: there is nothing to set aside
    DeleteFileW((dirName(settingsFile()) + L"\\" + Settings::backupName()).c_str());
    s.setProblemHandler({});
}

// Another copy of the program, as testWriting() starts it: changes one setting and ends.
int changeSetting(const wchar_t* root, const wchar_t* key, const wchar_t* value) {
    tw::hooks::setAppDataRoot(root);
    Settings& s = settings();
    if (!containsI(s.path(), kPrefix) || s.load() == Settings::Loaded::Unreadable) return 20;
    s.set(std::wstring(key), std::wstring(value));
    return s.flush(20000) ? 0 : 21;
}

// ---------------------------------------------------------------- the histories behind the graphs
struct Samples {   // a machine whose samples are made by hand
    std::shared_ptr<PerfSeries> series = std::make_shared<PerfSeries>();
    Snapshot s;
    int refreshMs = 1000;

    Samples() {
        s.monotonic = 1000;
        s.interval = 1;
    }
    void push(double after, float cpu) {
        s.monotonic += after;
        ++s.seq;
        s.sys.cpu.usage = cpu;
        series->push(s, refreshMs);
    }
    size_t slots() const { return series->cpu.size(); }
};

void testSeries() {
    Samples m;
    m.s.interval = 0;
    m.push(0, 50);
    CHECK(m.slots() == 0);   // the first sample has no rates
    m.s.interval = 1;
    m.push(1, 10);
    m.push(1, 20);
    CHECK(m.slots() == 2 && m.series->cpu.at(0) == 10 && m.series->cpu.back() == 20 && m.series->secondsPerSlot() == 1);
    m.push(0.2, 99);   // F5: a sample before its time stands for nothing
    CHECK(m.slots() == 2 && m.series->cpu.back() == 20);
    m.push(0.8, 30);
    CHECK(m.slots() == 3 && m.series->cpu.back() == 30);
    m.push(10, 40);   // a pause, or a machine that was asleep: the time passes all the same
    CHECK(m.slots() == 13 && m.series->cpu.at(3) == 40 && m.series->cpu.back() == 40);
    m.push(1, std::numeric_limits<float>::quiet_NaN());
    CHECK(m.slots() == 14 && m.series->cpu.back() == 0);

    // Samples that all come a little late: no slot is missing in the end, and none is made up.
    Samples late;
    for (int i = 0; i < 1000; ++i)
        late.push(1.04, static_cast<float>(i % 100));
    expect(late.slots() >= 1000 && late.slots() <= 1045, L"a thousand samples, each 4 % late",
           format(L"%zu slots", late.slots()));
    // For longer than is kept.
    Samples full;
    for (size_t i = 0; i < PerfSeries::kCap + 500; ++i)
        full.push(1, static_cast<float>(i % 100));
    CHECK(full.slots() == PerfSeries::kCap);
    full.push(1e6, 7);
    CHECK(full.slots() == PerfSeries::kCap && full.series->cpu.at(0) == 7 && full.series->cpu.back() == 7);
}

void testSpeeds() {
    Samples m;
    for (int i = 0; i < 60; ++i)
        m.push(1, static_cast<float>(i));
    // Twice as fast: every value stands for two slots.
    m.refreshMs = 500;
    m.push(0.5, 100);
    expect(m.series->secondsPerSlot() == 0.5 && m.slots() == 121 && m.series->cpu.back() == 100 &&
               m.series->cpu.at(0) == 0 && m.series->cpu.at(119) == 59 && m.series->cpu.at(118) == 59 &&
               m.series->cpu.at(117) == 58,
           L"at twice the speed the history covers the same time", format(L"%zu slots", m.slots()));
    // Four times slower: each slot is the average of what it covers.
    m.refreshMs = 2000;
    m.push(2, 100);
    const Ring& cpu = m.series->cpu;
    expect(m.series->secondsPerSlot() == 2 && m.slots() >= 30 && m.slots() <= 32 && cpu.back() == 100,
           L"and at a slower one", format(L"%zu slots", m.slots()));
    bool rising = true;
    for (size_t i = 1; i < cpu.size(); ++i)
        rising = rising && cpu.at(i) >= cpu.at(i - 1);
    CHECK(rising && cpu.at(0) < 5);
    // Paused, the slots keep their length.
    m.refreshMs = 0;
    m.push(2, 100);
    CHECK(m.series->secondsPerSlot() == 2);
}

void testDevices() {
    Samples m;
    DiskStats disk;
    disk.index = 1;
    disk.activePct = 25;
    disk.readBps = 1000;
    m.s.sys.disks = {disk};
    for (int i = 0; i < 5; ++i)
        m.push(1, 1);
    PerfSeries::Disk* one = m.series->disk(1);
    if (!CHECK(one && !m.series->disk(2))) return;
    CHECK(one->active.size() == 5 && one->active.back() == 25 && one->read.back() == 1000 && one->write.back() == 0 &&
          m.series->diskActiveMax.back() == 25);
    // Pulled out: its graph goes on at zero. Put back, it goes on where it was.
    m.s.sys.disks.clear();
    for (int i = 0; i < 3; ++i)
        m.push(1, 1);
    CHECK(m.series->disk(1) == one && one->active.size() == 8 && one->active.back() == 0 &&
          m.series->diskActiveMax.back() == 0);
    m.s.sys.disks = {disk};
    m.push(1, 1);
    CHECK(m.series->disk(1) == one && one->active.size() == 9 && one->active.back() == 25 &&
          m.series->disks.size() == 1);
    // Another one comes later: its graph is as long as it has been there.
    disk.index = 2;
    m.s.sys.disks.push_back(disk);
    m.push(1, 1);
    CHECK(m.series->disk(2) && m.series->disk(2)->active.size() == 1 && m.series->disk(1) == one &&
          m.series->disks.size() == 2);
    // Away for as long as the graphs reach back: forgotten, and its place is used for the next new one.
    m.s.sys.disks = {disk};
    m.push(static_cast<double>(PerfSeries::kCap) + 10, 1);
    CHECK(!m.series->disk(1) && m.series->disk(2));
    disk.index = 9;
    m.s.sys.disks.push_back(disk);
    m.push(1, 1);
    CHECK(m.series->disk(9) == one && one->active.size() == 1 && m.series->disks.size() == 2);

    // Processes: kept by what they are, not by their number, and let go some samples after they have gone.
    const auto process = [](u32 pid, u64 created) {
        auto id = std::make_shared<ProcIdentity>();
        id->pid = pid;
        id->createTime = created;
        ProcRow row;
        row.id = std::move(id);
        row.cpu = 5;
        return row;
    };
    Samples p;
    p.s.procs = {process(100, 1)};
    p.push(1, 1);
    p.push(1, 1);
    const std::shared_ptr<const ProcSeries> first = p.series->proc(ProcRef(100, 1));
    CHECK(first && first->cpu.size() == 2 && !p.series->proc(ProcRef(100, 2)));
    p.s.procs = {process(100, 2)};
    for (int i = 0; i < 30; ++i)
        p.push(1, 1);
    CHECK(!p.series->proc(ProcRef(100, 1)) && p.series->proc(ProcRef(100, 2)) &&
          p.series->proc(ProcRef(100, 2))->cpu.size() == 30);
    CHECK(first->cpu.size() == 2);   // whoever still shows it can go on doing so
    p.s.procs.clear();
    p.s.valid = false;   // no list this time: that is not "no processes"
    for (int i = 0; i < 30; ++i)
        p.push(1, 1);
    CHECK(p.series->proc(ProcRef(100, 2)) != nullptr);
}

// A sample in the middle of which memory runs out is given up. What it had begun must not trip up the
// samples after it: a process that got no history then gets one later, and the sweep for processes that
// have gone finds nothing half-made.
void testSeriesNoMemory() {
    const auto process = [](u32 pid) {
        auto id = std::make_shared<ProcIdentity>();
        id->pid = pid;
        id->createTime = 1;
        ProcRow row;
        row.id = std::move(id);
        row.cpu = 5;
        return row;
    };
    long failures = 0;
    bool whole = true;
    for (long n = 0; n < 2000; ++n) {
        Samples m;
        m.s.procs = {process(100), process(200)};
        m.push(1, 1);
        m.s.procs.push_back(process(300));   // a newcomer: it needs a history
        g_failIn = n;
        try {
            m.push(1, 1);
        } catch (const std::bad_alloc&) {
            ++failures;
        }
        const bool failed = g_failIn < 0;
        g_failIn = -1;
        // The newcomer has gone again before the next sample, so nobody comes back to finish what was
        // begun for it; the others go on, past the sample at which the gone are looked for.
        m.s.procs.pop_back();
        for (int i = 0; i < 20; ++i)
            m.push(1, 1);
        for (const u32 pid : {100u, 200u}) {
            const std::shared_ptr<const ProcSeries> history = m.series->proc(ProcRef(pid, 1));
            whole = whole && history && history->cpu.size() >= 20;
        }
        whole = whole && !m.series->proc(ProcRef(300, 1));
        if (!failed) break;   // every allocation of that sample has had its turn at failing
    }
    expect(failures > 0, L"a sample ran out of memory, at each of its allocations in turn",
           format(L"%ld times", failures));
    expect(whole, L"the processes that stayed have their histories, and the one that left has none");
}

// ---------------------------------------------------------------- threads
struct Outcomes {   // how often a job ran, and what was said of it
    std::atomic<int> ran{0}, told{0};
    std::atomic<int> last{-1};
    Lane::Finished finished() {
        return [this](Lane::Outcome o) {
            last = static_cast<int>(o);
            ++told;
        };
    }
    bool was(int runs, Lane::Outcome o) const { return ran == runs && told == 1 && last == static_cast<int>(o); }
};

void testLane() {
    static std::atomic<int> failures{0};
    setBackgroundFailureHandler([](const char*) { ++failures; });
    const Handle go(CreateEventW(nullptr, TRUE, FALSE, nullptr)), begun(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Lane lane(L"TaskWardenTest lane");
    std::vector<int> order;
    Outcomes first, a, b, c, other;
    Outcomes ordered, fails, memory, badEnd, last;
    lane.post(
        [&] {
            ++first.ran;
            SetEvent(begun.get());
            WaitForSingleObject(go.get(), 60000);
        },
        first.finished());
    if (WaitForSingleObject(begun.get(), 60000) != WAIT_OBJECT_0) abandon(L"the lane does not run");
    // While that one holds the lane: of three jobs for one slot only the last is done, in the place of the first.
    CHECK(lane.postLatest(1, [&] { ++a.ran; }, a.finished()));
    CHECK(lane.post([&] {
        order.push_back(1);
        ++ordered.ran;
    }));
    CHECK(lane.postLatest(
        2,
        [&] {
            order.push_back(2);
            ++other.ran;
        },
        other.finished()));
    CHECK(lane.postLatest(1, [&] { ++b.ran; }, b.finished()));
    CHECK(a.was(0, Lane::Outcome::Replaced));   // told at once, on this thread
    CHECK(lane.postLatest(
        1,
        [&] {
            order.push_back(0);
            ++c.ran;
        },
        c.finished()));
    CHECK(b.was(0, Lane::Outcome::Replaced));
    // A job that fails takes nothing with it.
    CHECK(lane.post(
        [&] {
            ++fails.ran;
            throw std::runtime_error("on purpose");
        },
        fails.finished()));
    CHECK(lane.post(
        [&] {
            ++memory.ran;
            throw std::bad_alloc();
        },
        memory.finished()));
    CHECK(lane.post([&] { ++badEnd.ran; },
                    [&](Lane::Outcome) {
                        ++badEnd.told;
                        throw std::runtime_error("on purpose, too");
                    }));
    CHECK(lane.post(
        [&] {
            order.push_back(3);
            ++last.ran;
        },
        last.finished()));
    CHECK(!first.told);
    SetEvent(go.get());
    CHECK(eventually([&] { return last.told == 1; }));
    CHECK(first.was(1, Lane::Outcome::Done) && c.was(1, Lane::Outcome::Done) && other.was(1, Lane::Outcome::Done) &&
          last.was(1, Lane::Outcome::Done));
    CHECK(fails.was(1, Lane::Outcome::Failed) && memory.was(1, Lane::Outcome::Failed) && badEnd.ran == 1 &&
          badEnd.told == 1);
    CHECK(a.told == 1 && b.told == 1 && failures == 2);   // (running out of memory is no fault to report)
    CHECK((order == std::vector<int>{0, 1, 2, 3}));

    // The end: what is queued is still done, what comes after is refused.
    std::atomic<int> done{0};
    for (int i = 0; i < 100; ++i)
        lane.post([&] { ++done; });
    lane.shutdown(60000);
    CHECK(done == 100);
    Outcomes refused;
    CHECK(!lane.post([&] { ++refused.ran; }, refused.finished()) && refused.was(0, Lane::Outcome::Refused));
    Outcomes refusedLatest;
    CHECK(!lane.postLatest(
              1, [&] { ++refusedLatest.ran; }, refusedLatest.finished()) &&
          refusedLatest.was(0, Lane::Outcome::Refused));

    // A lane whose job does not come back is left behind.
    const auto release = std::make_shared<Handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const auto stuck = std::make_shared<std::atomic<int>>(0);
    const double t0 = monotonicSeconds();
    {
        Lane other2(L"TaskWardenTest stuck lane");
        other2.post([release, stuck] {
            *stuck = 1;
            WaitForSingleObject(release->get(), 60000);
            *stuck = 2;
        });
        CHECK(eventually([&] { return *stuck == 1; }));
        other2.shutdown(100);
    }
    expect(monotonicSeconds() - t0 < 30, L"the end does not wait for a job that hangs",
           format(L"%.2f s", monotonicSeconds() - t0));
    SetEvent(release->get());
    CHECK(eventually([&] { return *stuck == 2; }));
    setBackgroundFailureHandler(nullptr);
}

void testWorkers() {
    Workers& workers = *new Workers;   // (never destroyed, as in the program: its threads use it to their very end)
    CHECK(workers.running() == 0 && workers.waitIdle(0) && !workers.ending());
    const auto release = std::make_shared<Handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::atomic<int> done{0};
    for (int i = 0; i < 8; ++i)
        CHECK(workers.run([release, &done, i] {
            WaitForSingleObject(release->get(), 60000);
            ++done;
            if (i == 3) throw std::runtime_error("on purpose");
        }));
    CHECK(workers.running() == 8 && !workers.waitIdle(50));
    workers.end();
    CHECK(workers.ending());   // for the work to ask; it is not cut short
    SetEvent(release->get());
    CHECK(workers.waitIdle(60000) && done == 8 && workers.running() == 0);
    int here = 0;
    workers.runOrHere([&here] { here = 1; });
    CHECK(workers.waitIdle(60000) && here == 1);
}

// The jobs of a lane that is had from there count as well: from when they are handed in until it is known what
// has become of them, and whoever asked has been told.
void testWorkersLane() {
    using Outcome = WorkLane::Outcome;
    const Handle go(CreateEventW(nullptr, TRUE, FALSE, nullptr)), begun(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Outcomes first, replaced, latest, fails, refused;
    Workers workers;
    const std::unique_ptr<WorkLane> lane = workers.lane(L"TaskWardenTest counted lane");
    CHECK(workers.running() == 0);
    lane->post(
        [&] {
            ++first.ran;
            SetEvent(begun.get());
            WaitForSingleObject(go.get(), 60000);
        },
        first.finished());
    if (WaitForSingleObject(begun.get(), 60000) != WAIT_OBJECT_0) abandon(L"the lane does not run");
    CHECK(workers.running() == 1);
    // While that one holds the lane.
    CHECK(lane->postLatest(1, [&] { ++replaced.ran; }, replaced.finished()) && workers.running() == 2);
    CHECK(lane->postLatest(1, [&] { ++latest.ran; }, latest.finished()) && workers.running() == 2);
    CHECK(replaced.was(0, Outcome::Replaced));
    CHECK(lane->post(
        [&] {
            ++fails.ran;
            throw std::bad_alloc();
        },
        fails.finished()));
    CHECK(workers.running() == 3 && !workers.waitIdle(50));
    SetEvent(go.get());
    CHECK(workers.waitIdle(60000) && workers.running() == 0);
    CHECK(first.was(1, Outcome::Done) && latest.was(1, Outcome::Done));
    CHECK(fails.was(1, Outcome::Failed) && replaced.was(0, Outcome::Replaced));

    lane->shutdown(60000);
    CHECK(!lane->post([&] { ++refused.ran; }, refused.finished()) && refused.was(0, Outcome::Refused));
    CHECK(workers.running() == 0);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && !wcscmp(argv[1], L"change-setting")) return changeSetting(argv[2], argv[3], argv[4]);
    // (Before anything asks for the folder of the settings: that is remembered.)
    const TempFolder profile(L"app");
    tw::hooks::setAppDataRoot(profile.path());
    return runCases(argc, argv, L"app_test",
                    {{L"stand-in", L"started in place of Task Manager", testStandIn},
                     {L"switches", L"what the command line may say", testSwitches},
                     {L"unknown-switches", L"and what it may not", testUnknownSwitches},
                     {L"test-switches", L"the switches of a program made for tests", testTestSwitches},
                     {L"relaunch", L"the command line of the copy that takes over", testRelaunch},
                     {L"quoting", L"arguments written so that they are read back", testQuoting},
                     {L"process-ids", L"process ids as they are typed", testProcessIds},
                     {L"placement", L"where the window was, written down and read back", testPlacement},
                     {L"paths", L"what is typed for the name of a file", testPaths},
                     {L"settings", L"reading a settings file, however it was made", testReading},
                     {L"settings-locked", L"a settings file that cannot be read", testUnreadable},
                     {L"settings-saved", L"writing settings, beside another copy", testWriting},
                     {L"settings-stuck", L"settings that cannot be written; setting them aside", testWritingFails},
                     {L"series", L"samples into the histories of the graphs", testSeries},
                     {L"speeds", L"the histories when the update speed changes", testSpeeds},
                     {L"devices", L"devices and processes that come and go", testDevices},
                     {L"series-no-memory", L"a sample that runs out of memory half-way", testSeriesNoMemory},
                     {L"lane", L"jobs one after the other on a thread", testLane},
                     {L"workers", L"work on threads of its own, counted", testWorkers},
                     {L"workers-lane", L"the jobs of a lane, counted with it", testWorkersLane}});
}
