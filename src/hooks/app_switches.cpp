// The table of the test switches. The build reads the names out of it - whatever stands here in quotes and
// begins with two dashes - and looks for each of them in the program that is handed out, where it must not
// be (res/test_switches.cmake). So nothing else in this file is written that way.
#include "hooks/test_only.h"

#include "hooks/app_args.h"

namespace app::hooks {

using namespace tw;

namespace {

using Text = std::wstring;

constexpr int kLongestMs = 24 * 60 * 60 * 1000;
bool milliseconds(const Text& text, int& out) {
    return numberTyped(text, 0, kLongestMs, out);
}

bool windowSize(const Text& v, int& width, int& height) {   // "1240x800"
    constexpr int kLeast = 200, kMost = 16000;
    const size_t x = v.find_first_of(L"xX");
    if (x == Text::npos) return false;
    return numberTyped(v.substr(0, x), kLeast, kMost, width) && numberTyped(v.substr(x + 1), kLeast, kMost, height);
}

bool scaleFactor(const Text& v, float& out) {
    wchar_t* end = nullptr;
    const double d = wcstod(v.c_str(), &end);
    if (v.empty() || *end || !(d >= 0.5 && d <= 8)) return false;
    out = (float)d;
    return true;
}

// "gdi,edit,dll:version.dll"
bool failures(const Text& v, std::vector<Text>& out) {
    constexpr std::wstring_view kDll = L"dll:";
    for (Text& what : split(v, L',')) {
        const bool dll = startsWithI(what, kDll) && what.size() > kDll.size();
        if (!dll && !isOneOf(what, {L"gdi", L"edit", L"menu", L"window", L"core"})) return false;
        out.push_back(std::move(what));
    }
    return true;
}

bool text(Text& to, const Text& value) {
    to = value;
    return true;
}
bool yes(bool& to) {
    return to = true;
}

constexpr bool kAgain = true;   // see SwitchSpec::again
struct TestSwitch : SwitchSpec {
    bool (*apply)(TestArgs& t, const Text& value);   // false: that is no value for this switch
};

const TestSwitch kSwitches[] = {
    // ---- where it works, and as what
    {L"--sandbox", Takes::Path, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.sandbox, v);
     }},
    {L"--instance-name", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.instanceName, v);
     }},
    {L"--install-log", Takes::Path, false,
     [](TestArgs& t, const Text& v) {
         return text(t.installLog, v);
     }},
    {L"--no-recover", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.noRecover);
     }},
    {L"--debug-readout", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.readout);
     }},

    // ---- driving the window, and what comes of it
    {L"--do", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.script, v);
     }},
    {L"--log", Takes::Path, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.log, v);
     }},
    {L"--timing", Takes::Path, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.timing, v);
     }},
    {L"--screenshot", Takes::Path, false,
     [](TestArgs& t, const Text& v) {
         return text(t.screenshot, v);
     }},
    {L"--delay", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return milliseconds(v, t.delayMs);
     }},
    {L"--scale", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return scaleFactor(v, t.scale);
     }},
    {L"--size", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return windowSize(v, t.width, t.height);
     }},
    {L"--rescue-test", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return milliseconds(v, t.rescueMs);
     }},
    {L"--rescue-log", Takes::Path, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.rescueLog, v);
     }},
    {L"--rescue-child-args", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.rescueChildArgs, v);
     }},

    // ---- failures, made or pretended
    {L"--debug-hang", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return milliseconds(v, t.hangMs);
     }},
    {L"--debug-crash", Takes::Value, false,
     [](TestArgs& t, const Text& v) {
         return text(t.crash, v);
     }},
    // (The same, and the restarted copy fails again.)
    {L"--debug-crash-keep", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.crash, v);
     }},
    {L"--debug-exhaust", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return text(t.exhaust, v);
     }},
    {L"--debug-budget", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return numberTyped(v, 0, 3, t.budget);
     }},
    {L"--debug-fail", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return failures(v, t.fail);
     }},

    // ---- how frames are drawn, checked and measured
    {L"--debug-verify-present", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.verifyPresent);
     }},
    {L"--debug-verify-frames", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.verifyFrames);
     }},
    {L"--debug-copy-whole", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.copyWhole);
     }},
    {L"--debug-no-move", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.noMove);
     }},
    {L"--debug-no-quiet-frames", Takes::Nothing, kAgain,
     [](TestArgs& t, const Text&) {
         return yes(t.noQuietFrames);
     }},
    {L"--debug-run-width", Takes::Value, kAgain,
     [](TestArgs& t, const Text& v) {
         return numberTyped(v, 1, 16384, t.runWidth);
     }},
};

}   // namespace

bool TestArgs::fails(const wchar_t* what) const {
    return std::any_of(fail.begin(), fail.end(), [&](const Text& w) { return equalsI(w, what); });
}

const SwitchSpec* TestSwitches::find(std::wstring_view name) const {
    for (const TestSwitch& s : kSwitches)
        if (name == s.name) return &s;
    return nullptr;
}

std::wstring TestSwitches::refusal(const SwitchSpec& s) const {
    if (!elevated_) return {};
    return Text(s.name) + L" is a test switch, and a copy that runs with administrator rights does not take test "
                          L"switches: they would let whoever started it steer it.";
}

bool TestSwitches::apply(const SwitchSpec& s, const std::wstring& value) {
    return static_cast<const TestSwitch&>(s).apply(args_, value);   // (find() gives out nothing else)
}

std::vector<std::wstring> testSwitchNames() {
    std::vector<Text> names;
    for (const TestSwitch& s : kSwitches)
        names.emplace_back(s.name);
    return names;
}

}   // namespace app::hooks
