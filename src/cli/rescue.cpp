// tw rescue-console and tw kill --kernel-only: the rescue console on the command line, and its way of
// ending a process without it. (The rescue screen is something else: the window program on a desktop of
// its own, taskwarden --rescue-screen.) Both are there for a system on which nothing else works, so this
// file is like the console itself: kernel calls only, and nothing is allocated.
#include "cli/cli.h"

#include "core/rescue_console.h"

namespace tw::cli {
namespace {

// To a console as text, to a file or pipe as UTF-8; without the characters a console acts on.
void say(DWORD which, const wchar_t* text) {
    const HANDLE h = GetStdHandle(which);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    wchar_t piece[128];
    while (*text) {
        int n = 0;
        for (; *text && n < (int)_countof(piece); ++n, ++text)
            piece[n] = isOrder(*text) && *text != L'\r' && *text != L'\n' ? L'?' : *text;
        if (*text && IS_HIGH_SURROGATE(piece[n - 1])) {   // the two halves of a character stay together
            --n;
            --text;
        }
        DWORD written = 0;
        if (WriteConsoleW(h, piece, (DWORD)n, &written, nullptr)) continue;
        char utf8[4 * _countof(piece)];
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, piece, n, utf8, sizeof(utf8), nullptr, nullptr);
        if (bytes <= 0 || !WriteFile(h, utf8, (DWORD)bytes, &written, nullptr)) return;
    }
}

int wrongLine(const wchar_t* what, const wchar_t* argument, const wchar_t* usage) {
    say(STD_ERROR_HANDLE, L"tw: ");
    say(STD_ERROR_HANDLE, what);
    say(STD_ERROR_HANDLE, argument);
    say(STD_ERROR_HANDLE, usage);
    return (int)Exit::Usage;
}

constexpr wchar_t kKillUsage[] = L"\r\nusage: tw kill --kernel-only <pid> [--tree] [--dry-run]\r\n";

// The number of a process: digits and nothing else.
bool parseProcessId(const wchar_t* text, unsigned& pid) {
    constexpr unsigned long long kLargest = 0xFFFFFFFF;
    unsigned long long n = 0;
    const wchar_t* digit = text;
    for (; *digit >= L'0' && *digit <= L'9' && n <= kLargest; ++digit)
        n = n * 10 + (unsigned)(*digit - L'0');
    if (*digit || digit == text || n > kLargest) return false;
    pid = (unsigned)n;
    return true;
}

// Ends the one process that is named from argv[first] on. Whatever is not understood stops it: a
// misspelt --dry-run must not end anything.
int endOne(int argc, wchar_t** argv, int first) {
    unsigned pid = 0;
    bool named = false, tree = false, dryRun = false;
    for (int i = first; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--kernel-only") == 0) continue;
        if (_wcsicmp(argv[i], L"--tree") == 0 || _wcsicmp(argv[i], L"-t") == 0) {
            tree = true;
        } else if (_wcsicmp(argv[i], L"--dry-run") == 0) {
            dryRun = true;
        } else if (argv[i][0] == L'-') {
            return wrongLine(L"ending a process with kernel calls alone does not go with ", argv[i], kKillUsage);
        } else if (named) {
            return wrongLine(L"--kernel-only ends one process, and here is another: ", argv[i], kKillUsage);
        } else if (parseProcessId(argv[i], pid)) {
            named = true;
        } else {
            return wrongLine(L"--kernel-only needs the number of a process, not ", argv[i], kKillUsage);
        }
    }
    if (!named) return wrongLine(L"--kernel-only needs the number of a process", L"", kKillUsage);
    wchar_t message[256] = L"";
    const int code = rescueEnd(pid, tree, dryRun, message, _countof(message));
    const DWORD where = code == kRescueEnded ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE;
    say(where, message);
    say(where, L"\r\n");
    return code;
}

}   // namespace

bool asksForHelp(const wchar_t* argument) {
    return _wcsicmp(argument, L"--help") == 0 || _wcsicmp(argument, L"-h") == 0 || wcscmp(argument, L"-?") == 0 ||
           wcscmp(argument, L"/?") == 0;
}

bool namesRescueConsole(const wchar_t* word) {
    return _wcsicmp(word, L"rescue-console") == 0 || _wcsicmp(word, L"rescue") == 0;
}

int rescueConsoleCommand(int argc, wchar_t** argv) {
    if (argc <= 2) {
        leaveStartFolder();
        return runRescueConsole(nullptr, false);
    }
    // (`rescue --end <pid> [--tree] [--dry-run]` is the older spelling of `kill --kernel-only`.)
    if (_wcsicmp(argv[2], L"--end") == 0) return endOne(argc, argv, 3);
    return wrongLine(L"the rescue console takes no arguments, and here is ", argv[2],
                     L"\r\nusage: tw rescue-console\r\n");
}

bool isKernelOnlyKill(int argc, wchar_t** argv) {
    if (argc < 3 || _wcsicmp(argv[1], L"kill") != 0) return false;
    bool asked = false;
    for (int i = 2; i < argc && wcscmp(argv[i], L"--") != 0; ++i) {   // (behind a "--" everything is a name)
        if (asksForHelp(argv[i])) return false;
        if (_wcsicmp(argv[i], L"--kernel-only") == 0) asked = true;
    }
    return asked;
}

int kernelOnlyKill(int argc, wchar_t** argv) {
    return endOne(argc, argv, 2);
}

}   // namespace tw::cli
