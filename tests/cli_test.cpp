// Tests for the command line of tw (src/cli): taking it apart, holding it against what a command takes,
// and the columns and the JSON it writes. Nothing here needs a console, and nothing is written to one.
#include "harness.h"

#include "cli/cli.h"

#include <cmath>
#include <limits>
#include <set>

using namespace tests;
using namespace tw;
using namespace tw::cli;

namespace {

bool contains(const std::wstring& text, const wchar_t* part) {
    return text.find(part) != std::wstring::npos;
}

struct Parsed {
    Args args;
    std::wstring problem;
    std::wstring words() const {
        std::wstring s;
        for (const std::wstring& w : args.pos)
            s += L"[" + w + L"]";
        return s;
    }
    std::wstring options() const {
        std::wstring s;
        for (const auto& [name, value] : args.opt)
            s += name + L"=" + value + L";";
        return s;
    }
};
Parsed parsed(std::vector<std::wstring> line) {
    line.insert(line.begin(), {L"tw", L"command"});
    std::vector<wchar_t*> argv;
    for (std::wstring& s : line)
        argv.push_back(s.data());
    argv.push_back(nullptr);
    Parsed p;
    p.problem = parseArgs(static_cast<int>(line.size()), argv.data(), 2, p.args);
    return p;
}
bool gives(std::vector<std::wstring> line, const wchar_t* options, const wchar_t* words = L"") {
    std::wstring all;
    for (const std::wstring& s : line)
        all += L" " + s;
    const Parsed p = parsed(std::move(line));
    return expect(p.problem.empty() && p.options() == options && p.words() == words, L"tw command" + all,
                  p.problem + L" " + p.options() + L" " + p.words());
}
bool refused(std::vector<std::wstring> line, const wchar_t* because) {
    std::wstring all;
    for (const std::wstring& s : line)
        all += L" " + s;
    const Parsed p = parsed(std::move(line));
    return expect(contains(p.problem, because), L"refused: tw command" + all, p.problem);
}

void testParsing() {
    gives({}, L"");
    gives({L"--sort=cpu"}, L"sort=cpu;");
    gives({L"--sort", L"cpu"}, L"sort=cpu;");
    gives({L"-s", L"cpu", L"notepad"}, L"sort=cpu;", L"[notepad]");
    gives({L"--sort", L"cpu", L"--sort=mem"}, L"sort=mem;");   // the last one counts
    gives({L"--filter", L"-svc"}, L"filter=-svc;");            // begins with a dash, and is no option
    gives({L"--filter=--json"}, L"filter=--json;");
    gives({L"--filter=a=b"}, L"filter=a=b;");
    refused({L"--filter", L"--json"}, L"--filter needs a value");
    refused({L"--filter", L"--"}, L"--filter needs a value");
    refused({L"--filter="}, L"--filter needs a value");
    refused({L"--filter", L""}, L"--filter needs a value");
    refused({L"--out"}, L"--out needs a value");
    refused({L"-n"}, L"--top needs a value");
    refused({L"--json=x"}, L"--json takes no value");
    refused({L"--json="}, L"--json takes no value");
    refused({L"--jsno"}, L"--jsno");
    refused({L"---json"}, L"---json");
    refused({L"-x"}, L"-x");
    gives({L"--watch"}, L"watch=;");
    gives({L"--watch", L"5"}, L"watch=5;");
    gives({L"--watch=5"}, L"watch=5;");
    gives({L"--watch", L"x"}, L"watch=;", L"[x]");
    gives({L"--watch", L"--json"}, L"json=;watch=;");
    refused({L"--watch="}, L"--watch needs a value");
    gives({L"-100", L"200"}, L"", L"[-100][200]");   // a place on a screen to the left
    gives({L"-"}, L"", L"[-]");
    gives({L"/?"}, L"help=;");
    gives({L"-?"}, L"help=;");
    gives({L"-h", L"--help"}, L"help=;");
    const Parsed p = parsed({L"a.exe", L"--", L"-x.exe", L"--json", L"--"});
    CHECK(p.problem.empty() && p.args.opt.empty() && p.words() == L"[a.exe][-x.exe][--json][--]" &&
          p.args.beforeDashes == 1);
    CHECK(p.args.get(L"json").empty() && !p.args.has(L"json") && p.args.num(L"top", 7) == 7);
    CHECK(parsed({L"--top", L"12"}).args.num(L"top", 7) == 12 && parsed({L"--top", L"abc"}).args.num(L"top", 7) == 7);
    // Every option there is can be written with its name, and has a name and a letter of its own.
    std::set<std::wstring> names;
    for (const Option& o : cli::options()) {
        expect(names.insert(L"--" + std::wstring(o.name)).second && (!o.letter || names.insert(o.letter).second),
               std::wstring(L"only one option is called ") + o.name);
        const std::wstring value = o.takes == Takes::Nothing  ? L""
                                   : o.takes == Takes::Choice ? split(o.value, L'|')[0]
                                                              : L"5m";
        const Parsed one =
            value.empty() ? parsed({L"--" + std::wstring(o.name)}) : parsed({L"--" + std::wstring(o.name), value});
        expect(one.problem.empty() && one.args.has(o.name) && one.args.get(o.name) == value && one.args.pos.empty(),
               std::wstring(L"--") + o.name, one.problem);
        if (o.letter)
            expect(
                parsed(value.empty() ? std::vector<std::wstring>{o.letter} : std::vector<std::wstring>{o.letter, value})
                    .args.has(o.name),
                o.letter);
    }
}

void testChecking() {
    const Command c{L"look",
                    nullptr,
                    L"<what> [<where>]",
                    1,
                    2,
                    {{L"sort"},
                     {L"json"},
                     {L"csv"},
                     {L"filter"},
                     {L"since"},
                     {L"top", 0, 100},
                     {L"watch", 1, 3600},
                     {L"pid", 1, 0xFFFFFFFFll}},
                    L"looks"};
    const auto problem = [&](std::vector<std::wstring> line) {
        line.insert(line.begin(), L"this");
        const Parsed p = parsed(std::move(line));
        return p.problem.empty() ? checkArgs(c, p.args) : L"not even parsed: " + p.problem;
    };
    for (const std::vector<std::wstring>& good : std::vector<std::vector<std::wstring>>{{},
                                                                                        {L"there"},
                                                                                        {L"--sort", L"cpu"},
                                                                                        {L"--top", L"0"},
                                                                                        {L"--top", L"100"},
                                                                                        {L"--watch"},
                                                                                        {L"--watch", L"3600"},
                                                                                        {L"--since", L"10m"},
                                                                                        {L"--pid", L"4294967295"},
                                                                                        {L"--json"},
                                                                                        {L"--csv"},
                                                                                        {L"--out", L"file.txt"},
                                                                                        {L"--out", L".\\-x"},
                                                                                        {L"--filter", L"-x"},
                                                                                        {L"--help"}})
        expect(problem(good).empty(), L"allowed: " + (good.empty() ? std::wstring(L"nothing") : good.front()),
               problem(good));
    const std::pair<std::vector<std::wstring>, const wchar_t*> bad[] = {
        {{L"--listen"}, L"--listen is not an option of 'tw look'"},
        {{L"there", L"and there"}, L"'and there'"},
        {{L"--json", L"--csv"}, L"at the same time"},
        {{L"--top", L"101"}, L"from 0 to 100"},
        {{L"--top", L"-1"}, L"from 0 to 100"},
        {{L"--top", L"abc"}, L"'abc'"},
        {{L"--top", L"1.5"}, L"'1.5'"},
        {{L"--top", L"9999999999999999999"}, L"from 0 to 100"},
        {{L"--watch", L"0"}, L"from 1 to 3600"},
        {{L"--pid", L"-5"}, L"'-5'"},
        {{L"--pid", L"4294967296"}, L"'4294967296'"},
        {{L"--sort", L"CPU"}, L"'CPU' is none of cpu|"},
        {{L"--sort", L"cpu|mem"}, L"is none of"},
        {{L"--since", L"10"}, L"time span"},
        {{L"--out", L"-x"}, L"looks like an option"},
    };
    for (const auto& [line, because] : bad)
        expect(contains(problem(line), because), L"refused: " + line.front() + L" " + line.back(), problem(line));
    CHECK(contains(checkArgs(c, Args{}), L"'tw look' needs <what>"));
    const std::wstring usage = usageLine(c);
    expect(usage.starts_with(L"tw look <what> [<where>] [--sort <cpu|") && contains(usage, L"[--json]") &&
               contains(usage, L"[--watch [<seconds>]]") && contains(usage, L"[--top <N>]"),
           L"the line that shows how it is used", usage);
}

void testNumbers() {
    double s = 0;
    CHECK(parseSpan(L"90s", s) && s == 90 && parseSpan(L"10m", s) && s == 600 && parseSpan(L"2H", s) && s == 7200 &&
          parseSpan(L"1.5d", s) && s == 129600 && parseSpan(L"0.5s", s) && s == 0.5 && parseSpan(L".5m", s) && s == 30);
    for (const wchar_t* no : {L"", L"s", L"abc", L"10", L"2w", L"0s", L"0.0h", L"-1h", L"+1h", L"1.2.3h", L"inf",
                              L"infs", L"nand", L"1e3s", L"0x1fs", L"1 h", L" 1h", L".s", L"99999999999999999s"})
        expect(!parseSpan(no, s), std::wstring(L"no time span: ") + no);
    i64 n = 0;
    CHECK(parseWhole(L"0", n) && n == 0 && parseWhole(L"-12", n) && n == -12 && parseWhole(L"007", n) && n == 7 &&
          parseWhole(L"999999999999999999", n) && n == 999999999999999999ll && parseWhole(L"-999999999999999999", n) &&
          n == -999999999999999999ll);
    for (const wchar_t* no :
         {L"", L"-", L"--1", L"+1", L"7zFM", L"1.0", L" 1", L"1 ", L"0x10", L"1000000000000000000", L"\xFF11"})
        expect(!parseWhole(no, n), std::wstring(L"no whole number: ") + no);
}

// What names a process is decided in the core, for the window as well (core/process.h).
void testTargets() {
    CHECK(pidTyped(L"4294967295") == 4294967295u && pidTyped(L"4") == 4u && pidTyped(L"0") == 0u);
    CHECK(pidTyped(L"00000001234") == 1234u);
    for (const wchar_t* no : {L"", L"7zFM", L"4294967296", L"-1", L"-0", L" 4", L"0x10", L"999999999999999999"})
        expect(!pidTyped(no), std::wstring(L"no process id: ") + no);
    for (const wchar_t* typed : {L"notepad", L"NOTEPAD.EXE", L"note*", L"n?tepad.exe", L"*"})
        expect(nameTyped(L"notepad.exe", typed), std::wstring(L"meant by it is notepad.exe: ") + typed);
    for (const wchar_t* typed : {L"", L"note", L"pad", L"notepad.", L"n*x"})
        expect(!nameTyped(L"notepad.exe", typed), std::wstring(L"not meant by it is notepad.exe: \"") + typed + L"\"");
    CHECK(nameTyped(L"System", L"system") && !nameTyped(L"a.b", L"a*c") && !nameTyped(L"", L""));
}

// Which command lines are for the parts that need nothing but the kernel: main() asks this before anything
// else is touched. (Only asked here: nothing is ended, and no console opened.)
void testKernelOnly() {
    const auto kernelOnly = [](std::vector<std::wstring> line) {
        line.insert(line.begin(), L"tw");
        std::vector<wchar_t*> argv;
        for (std::wstring& s : line)
            argv.push_back(s.data());
        argv.push_back(nullptr);
        return isKernelOnlyKill(static_cast<int>(line.size()), argv.data());
    };
    CHECK(kernelOnly({L"kill", L"--kernel-only", L"5"}) && kernelOnly({L"KILL", L"5", L"--Kernel-Only"}));
    CHECK(kernelOnly({L"kill", L"--kernel-only"}));
    CHECK(kernelOnly({L"kill", L"--kernel-only", L"5", L"--", L"--help"}));   // (behind the dashes it is a name)
    CHECK(!kernelOnly({L"kill", L"5"}) && !kernelOnly({L"kill", L"--", L"--kernel-only"}));
    CHECK(!kernelOnly({L"kill", L"--kernel-only", L"--help"}) && !kernelOnly({L"kill", L"-?", L"--kernel-only"}));
    CHECK(!kernelOnly({L"ps", L"--kernel-only"}) && !kernelOnly({L"--kernel-only", L"kill"}));
    CHECK(!kernelOnly({L"kill"}) && !kernelOnly({}));
    for (const wchar_t* word : {L"rescue", L"rescue-console", L"Rescue-Console"})
        CHECK(namesRescueConsole(word));
    for (const wchar_t* word : {L"", L"rescue-screen", L"--rescue-console"})
        CHECK(!namesRescueConsole(word));
}

void testColumns() {
    CHECK(cells(L"") == 0 && cells(L"plain") == 5 && cells(L"\u4E2D\u6587") == 4 && cells(L"\xD83D\xDE00") == 2 &&
          cells(L"e\u0301") == 1 && cells(L"\u00E9") == 1 && cells(L"\u2026") == 1);
    CHECK(cut(L"plain", 5) == L"plain" && cut(L"plain text", 5) == L"plai\u2026" && cut(L"plain", 1) == L"\u2026" &&
          cut(L"plain", 0).empty() && cut(L"plain", -3).empty() && cut(L"", 0).empty() && cut(L"", 5).empty());
    CHECK(cut(L"\u4E2D\u6587\u5B57", 5) == L"\u4E2D\u6587\u2026" && cut(L"\u4E2D\u6587\u5B57", 4) == L"\u4E2D\u2026" &&
          cut(L"\u4E2D", 1) == L"\u2026");
    // half an emoji is none
    CHECK(prefix(L"ab\xD83D\xDE00", 3) == L"ab" && prefix(L"ab\xD83D\xDE00", 4) == L"ab\xD83D\xDE00");
    CHECK(prefix(L"e\u0301x", 1) == L"e\u0301" && prefix(L"abc", 0).empty() && prefix(L"abc", -1).empty());
    CHECK(fit(L"ab", 5) == L"ab   " && fit(L"ab", 5, true) == L"   ab" && fit(L"abcdef", 5) == L"abcd\u2026" &&
          fit(L"ab", 0).empty() && fit(L"\u4E2D\u6587\u5B57", 4) == L"\u4E2D\u2026 ");
    CHECK(fit(L"a\x1B[2Jb", 20).find(L'\x1B') == std::wstring::npos &&
          fit(L"a\nb", 5).find(L'\n') == std::wstring::npos);
    // Whatever goes in: exactly as wide as asked for, and nothing but characters that can be shown.
    Random random(41);
    int wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        std::wstring text;
        const wchar_t* pieces[] = {L"a",    L"\u4E2D", L"\xD83D\xDE00", L"\u0301", L"\x1B",
                                   L"\r\n", L"\t",     L"\x202E",       L"\u200D"};
        for (u32 n = random.below(30); n; --n) {
            if (random.below(8))
                text += pieces[random.below(_countof(pieces))];
            else
                text += static_cast<wchar_t>(random.next());
        }
        const int width = static_cast<int>(random.below(25));
        const std::wstring s = fit(text, width, random.below(2) != 0);
        wrong += cells(s) != width ||
                 std::any_of(s.begin(), s.end(), [](wchar_t ch) { return ch < 0x20 || (ch >= 0x7F && ch < 0xA0); });
    }
    expect(wrong == 0, L"20000 columns are as wide as they should be", format(L"%d are not", wrong));

    const cli::Table table({{L"PID", 6, true}, {L"Name", 8, false, 2}, {L"Command", 0, false, 2}});
    CHECK(table.fixedWidth() == 6 + 2 + 8 + 2);
    CHECK(table.header() == L"   PID  Name      Command" &&
          table.row({L"4", L"System", L"a long command line"}) == L"     4  System    a long command line");
    CHECK(table.row({L"4", L"System", L"a long command line"}, 24) == L"     4  System    a lon\u2026" &&
          table.row({L"4", L"System", L"x"}, 10) == L"     4  Sy");
    CHECK(table.row({L"4"}) == L"     4" && table.row({}).empty() &&
          table.row({L"4", L"a", L"b", L"too many"}) == L"     4  a         b");
}

void testJson() {
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN(), kInf = std::numeric_limits<double>::infinity();
    CHECK(JsonObject().done() == L"{}");
    CHECK(JsonObject().number(L"a", kNaN).number(L"b", kInf).number(L"c", -kInf).done() ==
          L"{\"a\":null,\"b\":null,\"c\":null}");
    CHECK(JsonObject().number(L"a", 0.5).number(L"b", 3).number(L"c", -2).number(L"d", 1e15).done() ==
          L"{\"a\":0.500,\"b\":3,\"c\":-2,\"d\":1000000000000000}");
    CHECK(JsonObject().number(L"a", 9e15).done() == L"{\"a\":9000000000000000.000}");
    CHECK(JsonObject().text(L"a \"b\"", L"C:\\x\n\x1").flag(L"y", true).flag(L"n", false).done() ==
          L"{\"a \\\"b\\\"\":\"C:\\\\x\\n\\u0001\",\"y\":true,\"n\":false}");
    CHECK(JsonObject().json(L"list", jsonList({L"1", L"2"})).json(L"none", jsonList({})).done() ==
          L"{\"list\":[1,2],\"none\":[]}");
    CHECK(jsonLines({L"1", L"2"}) == L"[\n  1,\n  2\n]\n" && jsonLines({}) == L"[\n]\n");
    // Lone halves of characters would make a file no program can read.
    const std::wstring odd = JsonObject()
                                 .text(L"t", L"a\xD800"
                                             L"b\xDC00 \x7F\x85 \xD83D\xDE00")
                                 .done();
    size_t halves = 0;
    for (size_t i = 0; i < odd.size(); ++i) {
        if (IS_HIGH_SURROGATE(odd[i]) && i + 1 < odd.size() && IS_LOW_SURROGATE(odd[i + 1]))
            ++i;
        else
            halves += IS_SURROGATE_PAIR(odd[i], odd[i]) || IS_HIGH_SURROGATE(odd[i]) || IS_LOW_SURROGATE(odd[i]);
    }
    expect(halves == 0 && contains(odd, L"\xD83D\xDE00"), L"text with halves of characters", odd);
}

// The bar of `tw top`: as wide as asked for, whatever the figure.
void testMeter() {
    for (const int width : {1, 10, 40})
        for (const float pct : {0.f, 0.4f, 50.f, 99.9f, 100.f, 1000.f, -5.f, std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::infinity()}) {
            const std::wstring bar = meter(pct, width);
            expect(cells(bar) == width + 2 && bar.front() == L'[' && bar.back() == L']',
                   format(L"a bar %d wide for %g", width, pct), bar);
        }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"cli_test",
                    {{L"parsing", L"options, their values, words", testParsing},
                     {L"checking", L"what a command takes", testChecking},
                     {L"numbers", L"time spans, whole numbers", testNumbers},
                     {L"targets", L"process ids, names", testTargets},
                     {L"kernel-only", L"what is done with kernel calls alone", testKernelOnly},
                     {L"columns", L"text cut and padded to columns", testColumns},
                     {L"json", L"objects and lists", testJson},
                     {L"meter", L"the bars of tw top", testMeter}});
}
