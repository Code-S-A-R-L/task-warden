// tw - Task Warden command-line tool. Everything the GUI knows, scriptable: ps / tree / top,
// process control, system summary, ports, services, handles, file locks, live kernel events.
// This file has the table of the commands, the help made from it, and the way from a command line
// to a command; the commands themselves are in the files beside it.
#include "cli/cli.h"
#include "core/buildinfo.h"
#include "core/hardening.h"
#include "core/machine.h"
#include "core/rescue_console.h"

namespace tw::cli {
namespace {

// Every command: what it is called, what it takes, what the help says about it. The command line is
// checked against this, and `tw help` is written from it.
const std::vector<Command>& commands() {
    constexpr i64 kRows = 1'000'000'000, kDay = 86400, kYear = 366 * kDay, kLargestPid = 0xFFFFFFFF;
    static const std::vector<Allowed> forLists = {{L"sort"}, {L"top", 0, kRows}, {L"filter"},
                                                  {L"user"}, {L"cmd"},           {L"watch", 1, kDay},
                                                  {L"tree"}, {L"json"},          {L"csv"}};
    static const std::vector<Allowed> forTop = {{L"sort"}, {L"top", 0, kRows}, {L"filter"},
                                                {L"user"}, {L"cmd"},           {L"watch", 1, kDay}};
    static const std::vector<Allowed> forRecords = {
        {L"since"}, {L"last", 0, kRows}, {L"top", 0, kRows}, {L"json"}, {L"csv"}, {L"dir"}};
    static const std::vector<Allowed> forTrace = {
        {L"filter"}, {L"pid", 1, kLargestPid}, {L"seconds", 0, kYear}, {L"limit", 0, kRows}, {L"quiet"}};
    static const std::vector<Command> all = {
        {L"version", cmdVersion, L"", 0, 0, {}, L"which build this is, what is installed, what Ctrl+Shift+Esc opens"},
        {L"help", nullptr, L"[command]", 0, 3, {}, L"this text, or what one command takes"},
        {L"ps", cmdPs, L"", 0, 0, forLists,
         L"list processes (default command); a user with a question mark is assumed"},
        {L"tree", cmdTree, L"", 0, 0, forLists, L"process tree"},
        {L"top", cmdTop, L"", 0, 0, forTop, L"live view; Ctrl+C to exit"},
        {L"rescue-console",
         nullptr,
         L"",
         0,
         0,
         {},
         L"task manager in this console: select, end, suspend and start programs.\n(Older name: tw rescue.)"},
        {L"info", cmdInfo, L"<pid|name>", 1, 1, {}, L"everything about one process"},
        {L"kill",
         cmdKill,
         L"<pid|name>...",
         1,
         kAnyNumber,
         {{L"tree"}, {L"yes"}, {L"force"}, {L"dry-run"}, {L"kernel-only"}},
         L"end processes; asks first when there are several"},
        {L"suspend", cmdSuspend, L"<pid|name>", 1, 1, {{L"force"}}, L"stop a process where it is"},
        {L"resume", cmdResume, L"<pid|name>", 1, 1, {}, L"let it go on"},
        {L"priority",
         cmdPriority,
         L"<pid|name> <low|below|normal|above|high|realtime>",
         2,
         2,
         {{L"force"}},
         L"how it is served when the processor is busy"},
        {L"sys", cmdSys, L"", 0, 0, {{L"json"}}, L"CPU, memory, disks, network, GPU, battery"},
        {L"ports",
         cmdPorts,
         L"[filter]",
         0,
         1,
         {{L"listen"}, {L"json"}},
         L"network connections and the programs that have them"},
        {L"services", cmdServices, L"[filter]", 0, 1, {{L"running"}, {L"drivers"}}, L"Windows services"},
        {L"startup",
         cmdStartup,
         L"",
         0,
         0,
         {{L"all"}},
         L"programs that start with Windows or at sign-in. Not covered: services and\ndrivers (see tw services), "
         L"Winlogon, Active Setup, shell extensions"},
        {L"modules", cmdModules, L"<pid|name>", 1, 1, {}, L"the files a process has loaded"},
        {L"env", cmdEnv, L"<pid|name>", 1, 1, {}, L"its environment variables"},
        {L"handles", cmdHandles, L"<pid|name> [filter]", 1, 2, {}, L"open handles of a process"},
        {L"find", cmdFind, L"<text>", 1, 1, {}, L"which processes hold a handle whose name contains <text>"},
        {L"locks", cmdLocks, L"<file>", 1, 1, {}, L"which processes are locking a file"},
        {L"window-at",
         cmdWindowAt,
         L"<x> <y>",
         2,
         2,
         {},
         L"which process owns the window at that point of the screen (pixels)"},
        {L"taskbar",
         cmdTaskbar,
         L"",
         0,
         0,
         {},
         L"where the taskbar, its notification area and its last button are\n(what the readout goes by)"},
        {L"ping",
         cmdPing,
         L"<host>",
         1,
         1,
         {{L"seconds", 1, 600}},
         L"round trip to a host, as the taskbar readout measures it (4 seconds)"},
        {L"history", cmdHistory, L"[words]", 0, kAnyNumber, forRecords,
         L"every process that started, also those that have gone; words filter\n(a first word that is a command below "
         L"is found with: tw history list <word>)"},
        {L"history list", cmdHistory, L"[words]", 0, kAnyNumber, forRecords, nullptr},
        {L"history watch",
         cmdHistoryWatch,
         L"",
         0,
         0,
         {{L"seconds", 0, kYear}},
         L"record and print process starts and ends here and now (every one, as\nadministrator); also: tw history "
         L"--watch"},
        {L"history export", cmdHistoryExport, L"<file.csv|file.json> [words]", 1, kAnyNumber, forRecords,
         L"the same records into a file; times are in UTC. JSON has every text as it\nwas recorded, CSV has not quite: "
         L"see --csv"},
        {L"history clear",
         cmdHistoryClear,
         L"",
         0,
         0,
         {{L"yes"}, {L"dir"}},
         L"delete the recorded history (needs --yes)"},
        {L"history boot",
         cmdBootStatus,
         L"[status|on|off|import|trial]",
         0,
         0,
         {},
         L"have Windows record process starts from boot, also while Task Warden is\nnot running (on, off, import and "
         L"trial need administrator rights)"},
        {L"history boot status", cmdBootStatus, L"", 0, 0, {}, nullptr},
        {L"history boot on", cmdBootOn, L"", 0, 0, {}, nullptr},
        {L"history boot off", cmdBootOff, L"", 0, 0, {}, nullptr},
        {L"history boot import",
         cmdBootImport,
         L"",
         0,
         0,
         {{L"dir"}},
         L"take what has been recorded over into the history"},
        {L"history boot trial",
         cmdBootTrial,
         L"",
         0,
         0,
         {{L"seconds", 1, 600}},
         L"show what that capture records here, without switching it on (5 seconds)"},
        {L"ancestry",
         cmdAncestry,
         L"<pid|name>",
         1,
         1,
         {{L"json"}, {L"dir"}},
         L"who started it, and who started that, including ancestors that have exited"},
        {L"mothers",
         cmdMothers,
         L"",
         0,
         0,
         {{L"json"}, {L"dir"}},
         L"programs that start others and leave, and what would start them again"},
        {L"dump", cmdDump, L"<pid|name> [file]", 1, 2, {{L"full"}}, L"write a crash dump of a running process"},
        {L"trace", cmdTrace, L"[file reg net proc image disk | all]", 0, kAnyNumber, forTrace,
         L"live kernel events (administrator)"},
        {L"bench",
         cmdBench,
         L"",
         0,
         0,
         {{L"samples", 5, 1000}, {L"top", 5, 1000}, {L"gpu"}},
         L"measure what sampling costs on this machine"},
    };
    return all;
}

const Command* findCommand(std::wstring_view name) {
    for (const Command& c : commands())
        if (name == c.name) return &c;
    return nullptr;
}
// The command a person means by a word: in capitals or not, and by its older name, if it has one.
const Command* commandCalled(const std::wstring& word) {
    return namesRescueConsole(word.c_str()) ? findCommand(L"rescue-console") : findCommand(toLower(word));
}

// "history" and then "boot" and then "trial": as far as the words go on naming a command, they are
// taken for that (not behind a "--").
const Command* subCommand(const Command* c, Args& a) {
    while (a.beforeDashes) {
        const Command* sub = findCommand(std::wstring(c->name) + L" " + toLower(a.pos[0]));
        if (!sub) break;
        c = sub;
        a.pos.erase(a.pos.begin());
        --a.beforeDashes;
    }
    return c;
}

// ---------------------------------------------------------------- help
constexpr int kHelpColumn = 34;

// A name and what there is to say about it, line by line, in a column of its own.
std::wstring helpEntry(const std::wstring& name, const std::wstring& about) {
    const std::wstring indent((size_t)kHelpColumn, L' ');
    std::wstring text = L"  " + name;
    text += cells(text) < kHelpColumn - 1 ? std::wstring((size_t)(kHelpColumn - cells(text)), L' ') : L"\n" + indent;
    for (const wchar_t c : about) {
        text += c;
        if (c == L'\n') text += indent;
    }
    return text + L"\n";
}

std::wstring commandHelp(const Command& c) {
    std::wstring name = L"tw " + std::wstring(c.name);
    if (*c.words) name += L" " + std::wstring(c.words);
    std::wstring about = c.help ? c.help : L"";
    if (!c.options.empty() && !about.empty()) about += L"\n";
    for (size_t i = 0; i < c.options.size(); ++i)
        about += (i ? L" --" : L"--") + std::wstring(c.options[i].name);
    return helpEntry(name, about);
}

std::wstring optionHelp(const Option& o) {
    std::wstring name = (o.letter ? std::wstring(o.letter) + L", --" : L"    --") + o.name;
    if (o.takes != Takes::Nothing)
        name += (o.valueOptional ? L" [" : L" <") + std::wstring(o.value) + (o.valueOptional ? L"]" : L">");
    return helpEntry(name, o.help);
}

// `only`: one command (with those that begin with its name), or null for all of them.
void showHelp(const Command* only) {
    std::wstring text;
    if (!only)
        text = bold(L"tw \u2014 Task Warden command-line tool  " + versionText()) + L"\n\n";
    else if (!only->help)
        text = commandHelp(*only);
    for (const Command& c : commands())
        if (c.help && (!only || &c == only || startsWithI(c.name, std::wstring(only->name) + L" ")))
            text += commandHelp(c);
    // (`rescue-console` has none of these: it is not run from here.)
    if (!only || only->run)
        text +=
            L"\nOptions (every command except rescue-console takes --out; the others go where they are named above):\n";
    for (const Option& o : options()) {
        const bool named = only && std::any_of(only->options.begin(), only->options.end(),
                                               [&](const Allowed& x) { return std::wstring_view(x.name) == o.name; });
        if (!only || named || (only->run && o.everywhere)) text += optionHelp(o);
    }
    text += L"\n  A name that begins with '-' goes after '--': tw info -- -odd-name.exe\n\n"
            L"Exit codes:\n"
            L"  0  done\n"
            L"  1  something that was asked for was not done, or what was named is not there\n"
            L"  2  the command line is wrong; nothing was done\n"
            L"  3  what was printed is not everything: some of it could not be looked at (the message\n"
            L"     says what)\n"
            L"  rescue-console:     0 quit, 2 there is no console (or a wrong command line), 3 its\n"
            L"                      keyboard or screen could not be opened\n"
            L"  kill --kernel-only: 0 done, 1 Windows refused, 2 no such process (or a wrong command\n"
            L"                      line), 3 left alone because Windows cannot run without it, 4 the\n"
            L"                      processes could not be listed, 5 left alone because Windows does\n"
            L"                      not say whether it can run without it\n";
    out(text);
}
static_assert(kRescueQuit == 0 && kRescueNoConsole == 2 && kRescueNoAccess == 3,
              "the help lists the exit codes of the rescue console");
static_assert(kRescueEnded == 0 && kRescueRefused == 1 && kRescueNoProcess == 2 && kRescueVital == 3 &&
                  kRescueNoList == 4 && kRescueUnsure == 5,
              "the help lists the exit codes of kill --kernel-only");

// ---------------------------------------------------------------- from the command line to a command
// Says what is wrong with the command line. `c`: the command it was for, if that much is known.
int wrongLine(const std::wstring& what, const Command* c) {
    err(what);
    errLine(c ? L"usage: " + usageLine(*c) : std::wstring(L"see: tw help"));
    return (int)Exit::Usage;
}

int runCommandLine(int argc, wchar_t** argv) {
    std::wstring word = argc > 1 ? toLower(argv[1]) : std::wstring(L"ps");
    int first = 2;
    if (word == L"-h" || word == L"--help" || word == L"-?" || word == L"/?") {
        word = L"help";
    } else if (word == L"--version") {
        word = L"version";
    } else if (word.size() > 1 && word[0] == L'-') {   // "tw -n 10" means "tw ps -n 10"
        word = L"ps";
        first = 1;
    }
    const Command* c = commandCalled(word);
    if (!c) return wrongLine(L"unknown command '" + word + L"'", nullptr);

    Args a;
    if (const std::wstring wrong = parseArgs(argc, argv, first, a); !wrong.empty()) return wrongLine(wrong, c);
    const bool help = word == L"help" || a.has(L"help");
    if (word == L"help") {
        c = nullptr;
        if (!a.pos.empty()) {
            c = commandCalled(a.pos[0]);
            if (!c) return wrongLine(L"unknown command '" + a.pos[0] + L"'", nullptr);
            a.pos.erase(a.pos.begin());
            if (a.beforeDashes) --a.beforeDashes;
        }
    }
    if (c) c = subCommand(c, a);
    if (c && c->run == cmdHistory && a.has(L"watch")) {   // the older spelling of "history watch"
        c = findCommand(L"history watch");
        if (!a.get(L"watch").empty())
            return wrongLine(L"history --watch takes no number (--seconds says when to stop)", c);
        a.opt.erase(L"watch");
    }
    if (!help) {
        if (!c->run) return wrongLine(L"unknown command '" + word + L"'", nullptr);
        if (const std::wstring wrong = checkArgs(*c, a); !wrong.empty()) return wrongLine(wrong, c);
    }

    hardenForRights();
    acquireDebugPrivilege();   // (administrators only: to see and to end the processes of other users)
    if (const std::wstring no = moreOptions ? moreOptions->begin(a) : std::wstring(); !no.empty()) {
        err(no);
        return (int)Exit::Usage;
    }
    if (const std::wstring e = openOutput(a.get(L"out")); !e.empty()) {
        err(e);
        return (int)Exit::Failed;
    }
    const ScopeExit restore{[] {
        restoreConsole();
    }};   // (also when a command runs out of memory)
    if (help) {
        showHelp(c);
        return closeOutput(Exit::Ok);
    }
    const Exit result = c->run(a);
    if (moreOptions) moreOptions->end();
    return closeOutput(result);
}

}   // namespace
}   // namespace tw::cli

int wmain(int argc, wchar_t** argv) {
    using namespace tw::cli;
    tw::hardenProcess();   // before anything is loaded or read: see core/hardening.h
    // The rescue console, and its way of ending a process, need nothing but the kernel. So they are
    // decided on before anything else is touched. (The console also comes up whenever the libraries the
    // other commands rely on cannot be loaded.)
    if (argc > 1 && namesRescueConsole(argv[1]) && !(argc == 3 && asksForHelp(argv[2])))
        return rescueConsoleCommand(argc, argv);
    if (isKernelOnlyKill(argc, argv)) return kernelOnlyKill(argc, argv);
    try {
        if (!tw::haveDll(L"advapi32.dll")) {
            leaveStartFolder();
            return tw::runRescueConsole(L"Windows' security library is missing: only this console can run.", false);
        }
        return runCommandLine(argc, argv);
    } catch (const std::bad_alloc&) {
        // (Said without allocating anything.)
        static constexpr char kNoMemory[] = "tw: out of memory\r\n";
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), kNoMemory, sizeof(kNoMemory) - 1, &written, nullptr);
    } catch (const std::exception& e) {
        err(tw::widenAnsi(e.what()));
    }
    return (int)Exit::Failed;
}
