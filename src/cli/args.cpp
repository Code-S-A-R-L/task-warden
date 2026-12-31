// The command line: which options there are, taking it apart, and holding it against what a command takes.
#include "cli/cli.h"

namespace tw::cli {
namespace {

const Option* findOption(std::wstring_view name) {
    for (const Option& o : options())
        if (name == o.name) return &o;
    return nullptr;
}

bool isLong(std::wstring_view arg) {
    return arg.size() > 2 && arg.substr(0, 2) == L"--";
}

// The option an argument spells ("--sort", "--sort=cpu", "-s"), or null.
const Option* optionIn(std::wstring_view arg) {
    if (isLong(arg)) {
        arg.remove_prefix(2);
        return findOption(arg.substr(0, arg.find(L'=')));
    }
    if (arg == L"-?" || arg == L"/?") return findOption(L"help");
    for (const Option& o : options())
        if (o.letter && arg == o.letter) return &o;
    return nullptr;
}

bool isDigit(wchar_t c) {
    return c >= L'0' && c <= L'9';
}

// What is wrong with the value of an option, or nothing.
std::wstring valueProblem(const Option& o, const Allowed& limits, const std::wstring& value) {
    const std::wstring given = L"--" + std::wstring(o.name) + L": '" + value + L"' ";
    const std::vector<std::wstring> choices = split(o.value, L'|');
    i64 n = 0;
    double seconds = 0;
    switch (o.takes) {
        case Takes::Number:
            if (!parseWhole(value, n) || n < limits.min || n > limits.max)
                return given + format(L"is not a whole number from %lld to %lld", limits.min, limits.max);
            break;
        case Takes::Span:
            if (!parseSpan(value, seconds))
                return given + L"is not a time span (a number and its unit: 90s, 10m, 2h or 1d)";
            break;
        case Takes::Choice:
            if (std::find(choices.begin(), choices.end(), value) == choices.end())
                return given + L"is none of " + o.value;
            break;
        case Takes::Text:
            if (std::wstring_view(o.name) == L"out" && value[0] == L'-')
                return given + L"looks like an option, not like a file (write .\\" + value + L" if it is one)";
            break;
        case Takes::Nothing: break;
    }
    return {};
}

// The options there are in every tw.
std::vector<Option> ownOptions() {
    return {
        {L"sort", L"-s", Takes::Choice, L"cpu|mem|memory|io|gpu|threads|handles|start|pid|name|user",
         L"the order of the rows; in a tree, of the children of each process"},
        {L"top", L"-n", Takes::Number, L"N",
         L"only the first N rows (0: all); with history and bench, -n is short for\n--last and --samples"},
        {L"filter", L"-f", Takes::Text, L"text",
         L"name, command line, user, window title, service or exact PID. With trace:\nwords as on the Events page, all "
         L"of which must match: svchost pid:1234\n"
         L"proc:x op:registry path:x result:denied, and -word for what must not"},
        {L"user", L"-u", Takes::Text, L"name", L"only that user's processes"},
        {L"cmd", L"-c", Takes::Nothing, L"", L"show command lines instead of window titles / services"},
        {L"watch", L"-w", Takes::Number, L"seconds",
         L"repeat, every 2 seconds unless told otherwise (top: every second)", true},
        {L"tree", L"-t", Takes::Nothing, L"", L"ps: as a tree; kill: the process and everything it started"},
        {L"json", nullptr, Takes::Nothing, L"", L"machine-readable output"},
        {L"csv", nullptr, Takes::Nothing, L"",
         L"the same for a spreadsheet: a text that begins with = + - @ gets an\napostrophe in front, and a line "
         L"break becomes a blank"},
        {L"yes", L"-y", Takes::Nothing, L"", L"do it without asking"},
        {L"force", nullptr, Takes::Nothing, L"", L"also for a system-critical process, or the console this runs in"},
        {L"dry-run", nullptr, Takes::Nothing, L"", L"end nothing, only say what would be ended"},
        {L"kernel-only", nullptr, Takes::Nothing, L"",
         L"end one process, by its PID, with kernel calls only, as the rescue console\ndoes. Goes with --tree and "
         L"--dry-run. (Older spelling: tw rescue --end.)"},
        {L"listen", nullptr, Takes::Nothing, L"", L"only ports that wait for connections"},
        {L"running", nullptr, Takes::Nothing, L"", L"only services that run"},
        {L"drivers", nullptr, Takes::Nothing, L"", L"drivers as well"},
        {L"all", nullptr, Takes::Nothing, L"", L"the scheduled tasks that belong to Windows itself as well"},
        {L"since", nullptr, Takes::Span, L"span", L"only what started in the last 90s, 10m, 2h, 1d"},
        {L"last", nullptr, Takes::Number, L"N", L"only the latest N records (0: all)"},
        {L"dir", nullptr, Takes::Text, L"folder", L"the history files in that folder instead of the usual one"},
        {L"seconds", nullptr, Takes::Number, L"N",
         L"stop after that time (trace and history watch: 0, or left out, until Ctrl+C)"},
        {L"pid", L"-p", Takes::Number, L"N", L"only events of that process"},
        {L"limit", nullptr, Takes::Number, L"N", L"print at most N events (all are counted; 0: no limit)"},
        {L"quiet", nullptr, Takes::Nothing, L"", L"print no events, only the summary"},
        {L"full", nullptr, Takes::Nothing, L"", L"with all of the program's memory"},
        {L"samples", nullptr, Takes::Number, L"N", L"how many samples to take (40)"},
        {L"gpu", nullptr, Takes::Nothing, L"", L"measure with GPU figures"},
        {L"out", nullptr, Takes::Text, L"file", L"write the output to a file (UTF-8) instead of the console", false,
         true},
        {L"help", L"-h", Takes::Nothing, L"", L"show what a command takes", false, true},
    };
}

}   // namespace

constinit MoreOptions* moreOptions = nullptr;

const std::vector<Option>& options() {
    static const std::vector<Option> all = [] {
        std::vector<Option> made = ownOptions();
        if (moreOptions)
            for (const Option& o : moreOptions->options())
                made.push_back(o);
        return made;
    }();
    return all;
}

std::wstring Args::get(const wchar_t* name) const {
    auto it = opt.find(name);
    return it == opt.end() ? std::wstring() : it->second;
}

i64 Args::num(const wchar_t* name, i64 def) const {
    i64 n = 0;
    auto it = opt.find(name);
    return it != opt.end() && parseWhole(it->second, n) ? n : def;
}

std::wstring parseArgs(int argc, wchar_t** argv, int first, Args& a) {
    bool dashes = false;   // after "--" everything is a word, whatever it looks like
    for (int i = first; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (!dashes && arg == L"--") {
            dashes = true;
            continue;
        }
        // (A minus sign and a digit begin a number: a place on a screen to the left of the first one.)
        const bool looksLikeOption = arg == L"/?" || (arg.size() > 1 && arg[0] == L'-' && !isDigit(arg[1]));
        if (dashes || !looksLikeOption) {
            a.pos.push_back(arg);
            if (!dashes) a.beforeDashes = a.pos.size();
            continue;
        }
        const Option* o = optionIn(arg);
        if (!o) return L"unknown option '" + arg + L"' (a name that begins with '-' goes after '--')";
        const std::wstring name = L"--" + std::wstring(o->name);
        const size_t eq = isLong(arg) ? arg.find(L'=') : std::wstring::npos;
        const bool attached = eq != std::wstring::npos;   // --name=value
        std::wstring value = attached ? arg.substr(eq + 1) : std::wstring();
        if (o->takes == Takes::Nothing) {
            if (attached) return name + L" takes no value";
        } else {
            if (!attached && i + 1 < argc) {
                const std::wstring next = argv[i + 1];
                // An option that may stand alone takes only what can be its number; any other takes
                // the next argument, unless that is an option as well.
                const bool isValue =
                    o->valueOptional ? !next.empty() && isDigit(next[0]) : next != L"--" && !optionIn(next);
                if (isValue) {
                    value = next;
                    ++i;
                }
            }
            if (value.empty() && (attached || !o->valueOptional))
                return name + L" needs a value: " + name + L" <" + o->value + L">";
        }
        a.opt[o->name] = value;
    }
    return {};
}

std::wstring checkArgs(const Command& c, const Args& a) {
    const std::wstring command = L"'tw " + std::wstring(c.name) + L"'";
    for (const auto& [name, value] : a.opt) {
        const Option& o = *findOption(name);
        Allowed limits{o.name};
        bool allowed = o.everywhere;
        for (const Allowed& x : c.options) {
            if (name != x.name) continue;
            limits = x;
            allowed = true;
        }
        if (!allowed) return L"--" + name + L" is not an option of " + command;
        if (value.empty()) continue;
        if (std::wstring problem = valueProblem(o, limits, value); !problem.empty()) return problem;
    }
    if (a.has(L"json") && a.has(L"csv")) return L"--json and --csv cannot be had at the same time";
    if (a.pos.size() < c.minWords) return command + L" needs " + c.words;
    if (a.pos.size() > c.maxWords) return command + L" does not know what to do with '" + a.pos[c.maxWords] + L"'";
    return {};
}

std::wstring usageLine(const Command& c) {
    std::wstring line = L"tw " + std::wstring(c.name);
    if (*c.words) line += L" " + std::wstring(c.words);
    for (const Allowed& x : c.options) {
        const Option& o = *findOption(x.name);
        line += L" [--" + std::wstring(o.name);
        if (o.takes != Takes::Nothing)
            line += (o.valueOptional ? L" [<" : L" <") + std::wstring(o.value) + (o.valueOptional ? L">]" : L">");
        line += L"]";
    }
    return line;
}

bool parseWhole(std::wstring_view text, i64& n) {
    const bool negative = !text.empty() && text[0] == L'-';
    if (negative) text.remove_prefix(1);
    if (text.empty() || text.size() > 18) return false;   // (18 digits always fit)
    i64 value = 0;
    for (wchar_t c : text) {
        if (!isDigit(c)) return false;
        value = value * 10 + (c - L'0');
    }
    n = negative ? -value : value;
    return true;
}

bool parseSpan(std::wstring_view text, double& seconds) {
    if (text.size() < 2 || text.size() > 16) return false;
    double unit = 0;
    switch (text.back()) {
        case L's':
        case L'S': unit = 1; break;
        case L'm':
        case L'M': unit = 60; break;
        case L'h':
        case L'H': unit = 3600; break;
        case L'd':
        case L'D': unit = 86400; break;
        default: return false;
    }
    double n = 0, place = 0;   // `place`: what the latest digit behind the point counts for; 0: no point yet
    for (wchar_t c : text.substr(0, text.size() - 1)) {
        if (c == L'.' && place == 0) {
            place = 1;
        } else if (!isDigit(c)) {
            return false;
        } else if (place == 0) {
            n = n * 10 + (c - L'0');
        } else {
            place /= 10;
            n += (c - L'0') * place;
        }
    }
    seconds = n * unit;
    return seconds > 0;
}

}   // namespace tw::cli
