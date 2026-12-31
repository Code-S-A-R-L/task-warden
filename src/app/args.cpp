#include "app/args.h"

#include "core/process.h"

namespace app {

using namespace tw;

// ================================================================ values
bool numberTyped(const std::wstring& text, int min, int max, int& out) {
    const auto isDigit = [](wchar_t ch) {
        return ch >= L'0' && ch <= L'9';
    };
    if (text.empty() || text.size() > 9 || !std::all_of(text.begin(), text.end(), isDigit)) return false;
    const int v = _wtoi(text.c_str());
    if (v < min || v > max) return false;
    out = v;
    return true;
}

bool isOneOf(const std::wstring& text, std::initializer_list<const wchar_t*> choices) {
    return std::any_of(choices.begin(), choices.end(), [&](const wchar_t* c) { return equalsI(text, c); });
}

namespace {

bool pick(const std::wstring& text, std::initializer_list<const wchar_t*> choices, std::wstring& out) {
    if (!isOneOf(text, choices)) return false;
    out = text;
    return true;
}

bool taskmgrChoice(const std::wstring& v, std::optional<TaskMgrChoice>& out) {
    if (equalsI(v, L"on"))
        out = TaskMgrChoice::On;
    else if (equalsI(v, L"off"))
        out = TaskMgrChoice::Off;
    else if (equalsI(v, L"keep"))
        out = TaskMgrChoice::Keep;
    else
        return false;
    return true;
}

bool onOrOff(const std::wstring& v, std::optional<bool>& out) {
    if (!isOneOf(v, {L"on", L"off"})) return false;
    out = equalsI(v, L"on");
    return true;
}

// A path is taken as it was meant where the program was started: the program moves its own current
// folder elsewhere (see main.cpp), and a copy that takes over is started from there.
std::wstring absolutePath(const std::wstring& path) {
    std::wstring full = fullPath(path);
    return full.empty() ? path : full;
}

// ---------------------------------------------------------------- the switches
constexpr bool kAgain = true;   // see SwitchSpec::again
struct Switch : SwitchSpec {
    bool (*apply)(Args& a, const std::wstring& value);   // false: that is no value for this switch
};

// What a copy that takes over must not get: anything that was meant once. Settings that were reset
// would be wiped again after every restart, and a copy that was started hidden at sign-in, whose
// window the user has opened since, would come back hidden.
const Switch kSwitches[] = {
    // ---- the window
    {L"--new-instance", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.newInstance = true;
     }},
    {L"--no-activate", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.noActivate = true;
     }},
    {L"--safe-mode", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.safeGraphics = true;
     }},
    {L"--safe", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.safeGraphics = true;
     }},
    {L"--reset-settings", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.window.resetSettings = true;
     }},
    {L"--summon", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.summon = true;
     }},
    {L"--hidden", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.window.hidden = true;
     }},
    {L"--tray", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.window.hidden = true;
     }},
    {L"--rescue-screen", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.window.rescueScreen = true;
     }},
    // (its former name)
    {L"--rescue", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.window.rescueScreen = true;
     }},
    {L"--rescue-console", Takes::Nothing, kAgain,
     [](Args& a, const std::wstring&) {
         return a.window.rescueConsole = true;
     }},
    {L"--page", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         a.window.page = v;
         return true;
     }},
    {L"--filter", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         a.window.filter = v;
         return true;
     }},
    {L"--mode", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         return pick(v, {L"tree", L"apps", L"groups", L"users", L"list"}, a.window.mode);
     }},
    {L"--select", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         a.window.select = v;
         return true;
     }},
    {L"--details", Takes::Maybe, kAgain,
     [](Args& a, const std::wstring& v) {
         a.window.details = v;
         return true;
     }},
    {L"--theme", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         return pick(v, {L"dark", L"light", L"system"}, a.window.theme);
     }},
    {L"--scroll", Takes::Value, kAgain,
     [](Args& a, const std::wstring& v) {
         return pick(v, {L"smooth", L"jump"}, a.window.scroll);
     }},

    // ---- installing
    {L"--install", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.machine.install = true;
     }},
    {L"--uninstall", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.machine.uninstall = true;
     }},
    {L"--taskmgr-only", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.machine.taskmgrOnly = true;
     }},
    {L"--taskmgr", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         return taskmgrChoice(v, a.machine.taskmgr);
     }},
    {L"--boot-capture", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         return onOrOff(v, a.machine.bootCapture);
     }},
    {L"--machine-only", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.machine.machineOnly = true;
     }},
    {L"--report-pipe", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         a.machine.reportPipe = v;
         return true;
     }},

    // ---- from one copy of the program to another
    {L"--recover", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         int rung = 0;
         if (!numberTyped(v, (int)RecoveryRung::Everything, (int)RecoveryRung::Console, rung)) return false;
         a.internal.recover = (RecoveryRung)rung;
         return true;
     }},
    {L"--after", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         const std::optional<u32> pid = pidTyped(v);
         a.internal.afterPid = pid.value_or(0);
         return pid.has_value();
     }},
    {L"--rescue-child", Takes::Nothing, 0,
     [](Args& a, const std::wstring&) {
         return a.internal.rescueChild = true;
     }},
    {L"--rescue-id", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         a.internal.rescueId = v;
         return true;
     }},
    {L"--rescue-parent", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         a.internal.rescueParent = v;
         return true;
     }},
    {L"--return-desktop", Takes::Value, 0,
     [](Args& a, const std::wstring& v) {
         a.internal.returnDesktop = v;
         return true;
     }},
};

const Switch* ownSwitch(std::wstring_view name) {
    for (const Switch& s : kSwitches)
        if (name == s.name) return &s;
    return nullptr;
}

// Written the way switches are, in this program ("--page") or in others ("-page", "/page"). A dash by itself is
// a word like any other.
bool looksLikeSwitch(std::wstring_view arg) {
    return arg.size() > 1 && (arg[0] == L'-' || arg[0] == L'/');
}

// Several things that exclude each other, or a choice without anything it could apply to.
std::wstring contradiction(const Args& a) {
    const Args::Machine& m = a.machine;
    if ((int)m.install + (int)m.uninstall + (int)m.taskmgrOnly + (int)m.bootCapture.has_value() > 1)
        return L"--install, --uninstall, --taskmgr-only and --boot-capture each do one thing: only one of them can be "
               L"given.";
    if (m.taskmgrOnly && !m.taskmgr) return L"--taskmgr-only needs --taskmgr on, off or keep.";
    if (m.taskmgr && !m.asked()) return L"--taskmgr goes with --install or --taskmgr-only.";
    return {};
}

}   // namespace

std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    // How a program's command line is taken apart again: a run of backslashes stands for itself -
    // except before a quote, where two of them make one, and the quote after an odd one is a
    // character instead of the end.
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        out.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        out += ch;
    }
    out.append(2 * slashes, L'\\');   // (the closing quote comes next)
    return out + L"\"";
}

Args parseArgs(std::span<const wchar_t* const> argv, MoreSwitches* more) {
    Args a;
    // Windows started us in place of Task Manager (Ctrl+Shift+Esc, the taskbar menu, the
    // Ctrl+Alt+Del screen): the user is asking for a task manager, now. For an administrator's
    // account that start comes with administrator rights and without a question, and the rest of the
    // command line is whatever the program that asked for Task Manager chose to put there. So that
    // start is recognised by something its caller cannot supply or take away: the marker Windows
    // itself puts first, from the registration only an administrator can write (see standInMarker).
    // Nothing after it is read. (A registration made before the marker existed: Windows puts the
    // path of Task Manager first.)
    if (!argv.empty() && (wcscmp(argv[0], standInMarker()) == 0 || equalsI(baseName(argv[0]), L"taskmgr.exe"))) {
        a.standsIn = true;
        a.window.summon = true;
        a.relaunchArgs = L"--summon";
        return a;
    }

    constexpr size_t kLongestShown = 60;   // (of a text that anybody can have written)
    auto complain = [&](std::wstring text) {
        if (a.problem.empty()) a.problem = std::move(text);
    };
    // Passing over a switch and carrying on would do something else than was asked for: for real, say, what
    // was to be done in some other way than for real. The whole command line is refused instead. (The rest
    // of it is read all the same: it says whom to tell.)
    auto refuse = [&](std::wstring why) {
        if (a.refusal.empty()) a.refusal = std::move(why);
    };
    const auto isSwitch = [more](const wchar_t* arg) {
        return ownSwitch(arg) || (more && more->find(arg));
    };
    for (size_t i = 0; i < argv.size(); ++i) {
        const Switch* const own = ownSwitch(argv[i]);
        const SwitchSpec* const s = own ? own : more ? more->find(argv[i]) : nullptr;
        if (!s) {
            // (Any other word is a leftover of whatever started us.)
            const std::wstring shown = std::wstring(argv[i]).substr(0, kLongestShown);
            if (looksLikeSwitch(argv[i])) refuse(L"There is no switch " + shown + L" in this program.");
            continue;
        }
        // (A value may well begin with a dash - a filter, say - but it is not another switch.)
        const bool valueFollows = s->takes != Takes::Nothing && i + 1 < argv.size() && !isSwitch(argv[i + 1]) &&
                                  !(s->takes == Takes::Maybe && argv[i + 1][0] == L'-');
        std::wstring value;
        if (valueFollows) value = argv[++i];
        if (std::wstring no = own ? std::wstring() : more->refusal(*s); !no.empty()) {
            refuse(std::move(no));
            continue;
        }
        if (!valueFollows && (s->takes == Takes::Value || s->takes == Takes::Path)) {
            complain(std::wstring(s->name) + L" needs a value.");
            continue;
        }
        if (s->takes == Takes::Path) value = absolutePath(value);
        if (!(own ? own->apply(a, value) : more->apply(*s, value))) {
            complain(std::wstring(s->name) + L" does not take \"" + value.substr(0, kLongestShown) + L"\".");
            continue;
        }
        if (s->again) {
            a.relaunchArgs += (a.relaunchArgs.empty() ? L"" : L" ") + std::wstring(s->name);
            const bool needsValue = s->takes == Takes::Value || s->takes == Takes::Path;
            if (needsValue || !value.empty()) a.relaunchArgs += L" " + quoteArg(value);
        }
    }
    if (std::wstring c = contradiction(a); !c.empty()) complain(std::move(c));
    if (!a.refusal.empty()) a.refusal += L" Nothing was done.";
    return a;
}

}   // namespace app
