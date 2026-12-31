// core/startup_parse: shortcut files out of the Startup folders, and the command lines of start-up
// entries. Both were written by whoever installed the entry. An input is a shortcut file, and the same
// bytes once more as a command line.
#include "fuzz.h"

#include "core/startup_parse.h"

using namespace fuzz;
using namespace tw::startupparse;

namespace {

// A computer on which some of the paths that are asked for exist: which ones follows from the text.
struct MadeUp {
    size_t asked = 0;
    ProgramLookup lookup() {
        ProgramLookup l;
        l.expand = [](const std::wstring& s) {
            return s;
        };
        l.exists = [this](const std::wstring& path) {
            ++asked;
            return path.size() % 3 == 0;
        };
        l.appPath = [](const std::wstring& name) {
            return name.size() % 2 ? std::wstring() : L"D:\\" + name;
        };
        l.searchDirs = {L"C:\\Windows\\System32", L"C:\\Windows"};
        return l;
    }
};

void tryCommandLine(const std::wstring& line) {
    constexpr size_t kMostLooks = 256;   // at the disk, for one entry
    MadeUp pc;
    (void)resolveProgram(line, pc.lookup());
    require(pc.asked <= kMostLooks, "a command line that costs a look at the disk for each of its blanks");
    for (const std::wstring& candidate : programCandidates(line))
        require(candidate.size() <= line.size(), "a program that is longer than the command line");
    (void)unquote(line);
    (void)runsOtherCode(line);
    (void)isClassId(line);
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using namespace samples;
    const Bytes good = shortcut(L"C:\\a b\\x.exe", L"/one"),
                variable = shortcutWithVariables(L"%SystemRoot%\\x.exe", L"/one");
    std::vector<Seed> out{{"whole", good}, {"with-variables", variable}, {"no-arguments", shortcut(L"C:\\x.exe", L"")}};
    const auto with32 = [&](const char* name, size_t at, u32 v) {
        Bytes b = good;
        memcpy(&b[at], &v, sizeof(v));
        out.push_back({name, b});
    };
    with32("every-flag", kLinkFlags, 0xFFFFFFFF);
    with32("no-flag", kLinkFlags, 0);
    with32("location-of-4-gb", kLinkInfo, 0xFFFFFFFF);
    with32("location-of-three-bytes", kLinkInfo, 3);
    with32("path-at-the-end", kLinkInfo + 28, static_cast<u32>(good.size() - kLinkInfo - 1));
    with32("path-on-the-network", kLinkInfo + 8, 2);
    out.push_back({"variables-cut-off", Bytes(variable.begin(), variable.end() - 200)});
    const auto line = [&](const char* name, std::wstring_view text) {
        Bytes b;
        putWide(b, text, false);
        out.push_back({name, b});
    };
    line("command-line", L"C:\\Program Files\\app one\\run.exe /x \"a b\"");
    line("command-line-quoted", L"\"C:\\never closed");
    line("command-line-blanks", L"C:\\a b c d e f g h i j k l m n o p q r s t u v w x y z");
    line("command-line-far", L"\\\\server\\share\\tool.exe /x");
    line("class-id", L"{01234567-89ab-CDEF-0123-456789abcdef}");
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Shortcut link;
    if (parseShortcut(data, size, link)) {
        // (A target is made of two texts, each no longer than the file. In the old alphabet a character is one byte.)
        require(link.target.size() <= 2 * size + 1 && link.arguments.size() <= size,
                "a shortcut that says more than there is in it");
        tryCommandLine(link.arguments);
    }
    tryCommandLine(wideOf(data, std::min<size_t>(size, 8192)));
    (void)approvedSaysEnabled(size % 2 ? REG_BINARY : REG_SZ, data, size);
    return 0;
}
