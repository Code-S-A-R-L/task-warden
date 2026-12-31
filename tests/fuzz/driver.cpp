// The part of a fuzz program that is not its target: see fuzz.h. With TW_FUZZ_ENGINE the main function is
// libFuzzer's; without it, this one tries the known inputs again.
#include "fuzz.h"

#include "../harness.h"

namespace fuzz {

void fail(const char* what) {
    // (which input it was: libFuzzer says so itself)
    fprintf(stderr, "\nWRONG: %s   %ls\n", what, tests::report().running);
    fflush(stderr);
    abort();   // (libFuzzer takes this for a crash, and keeps the input)
}

}   // namespace fuzz

namespace {

using fuzz::Bytes;
using fuzz::Seed;
using namespace tw;

int makeCorpus(const std::wstring& folder) {
    if (!createFolders(fullPath(folder))) {
        wprintf(L"%s cannot be made: %s\n", folder.c_str(), errorMessage(GetLastError()).c_str());
        return tests::kExitFailed;
    }
    const std::vector<Seed> all = fuzz::seeds();
    try {
        for (const Seed& s : all)
            tests::writeFile(fullPath(folder) + L"\\" + widen(s.name), s.bytes);
    } catch (const tests::Abandoned& e) {
        wprintf(L"%s\n", e.why.c_str());
        return tests::kExitFailed;
    }
    wprintf(L"%zu inputs written to %s\n", all.size(), folder.c_str());
    return tests::kExitPassed;
}

}   // namespace

#ifdef TW_FUZZ_ENGINE

// Called by libFuzzer before it looks at its command line.
extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv) {
    if (*argc != 3 || strcmp((*argv)[1], "--make-corpus") != 0) return 0;
    const int code = makeCorpus(widenAnsi((*argv)[2]));
    fflush(stdout);
    _exit(code);
}

#else

namespace {

// From a block of exactly this size, so that a read past the end is a read past the end.
void run(const Bytes& input) {
    const std::unique_ptr<u8[]> exact(new u8[input.empty() ? 1 : input.size()]);
    if (!input.empty()) memcpy(exact.get(), input.data(), input.size());
    LLVMFuzzerTestOneInput(exact.get(), input.size());
}

// One of the small changes that damage or malice make to a file.
void change(Bytes& b, const std::vector<Seed>& others, tests::Random& random) {
    if (b.empty()) {
        b.push_back(random.byte());
        return;
    }
    const u32 size = static_cast<u32>(b.size()), at = random.below(size);
    const auto begin = b.begin() + at;
    switch (random.below(8)) {
        case 0: b[at] = random.byte(); break;
        case 1: b[at] ^= static_cast<u8>(1u << random.below(8)); break;
        case 2: b[at] = random.below(2) ? 0xFF : 0; break;
        case 3: b.resize(at); break;   // cut short
        case 4: b.erase(begin, begin + 1 + random.below(std::min(size - at, 16u))); break;
        case 5: b.insert(begin, 1 + random.below(16), random.byte()); break;
        case 6: {   // a number at the edge of what fits
            constexpr u32 kEdges[] = {0,      1,      0x7F,       0x80,       0xFF,       0x7FFF,
                                      0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF};
            const u32 v = kEdges[random.below(static_cast<u32>(std::size(kEdges)))];
            memcpy(&b[at], &v, std::min<size_t>(size - at, random.below(2) ? 2 : 4));
            break;
        }
        default: {   // the end of another input
            const Bytes& other = others[random.below(static_cast<u32>(others.size()))].bytes;
            const size_t from = other.empty() ? 0 : random.below(static_cast<u32>(other.size()));
            b.resize(at);
            b.insert(b.end(), other.begin() + static_cast<ptrdiff_t>(from), other.end());
        }
    }
}

// The files of a folder. False: there is no such folder.
bool addFolder(const std::wstring& folder, std::vector<Seed>& inputs) {
    const DWORD attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return true;
    const ScopeExit close{[&] {
        FindClose(find);
    }};
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const bool nothing = !fd.nFileSizeHigh && !fd.nFileSizeLow;
        inputs.push_back({narrow(fd.cFileName), nothing ? Bytes() : tests::readFile(folder + L"\\" + fd.cFileName)});
    } while (FindNextFileW(find, &fd));
    return true;
}

int replay(const std::vector<std::wstring>& folders, u32 rounds, bool verbose) {
    std::vector<Seed> inputs = fuzz::seeds();
    std::wstring missing;
    for (const std::wstring& folder : folders)
        if (!addFolder(folder, inputs))
            missing += L"  there is no folder " + folder + L": make it with --make-corpus\n";
    // (What a crash is reported for. The changes are the same on every run.)
    static std::wstring running;
    size_t tried = 0;
    for (size_t i = 0; i < inputs.size(); ++i) {
        tests::Random random(static_cast<u32>(i) + 1);
        for (u32 round = 0; round <= rounds; ++round) {
            Bytes input = inputs[i].bytes;
            if (round)
                for (u32 n = 1 + random.below(4); n > 0; --n)
                    change(input, inputs, random);
            running = widen(inputs[i].name) + format(L", change %u", round);
            tests::report().running = running.c_str();
            if (verbose) {
                wprintf(L"%s (%zu bytes)\n", running.c_str(), input.size());
                fflush(stdout);
            }
            run(input);
            ++tried;
        }
    }
    wprintf(L"%zu inputs tried (%zu of them as they are)\n%s", tried, inputs.size(), missing.c_str());
    // (not a failure, and not a pass: ctest shows it as skipped)
    return missing.empty() ? tests::kExitPassed : tests::kExitNothingChecked;
}

int usage() {
    wprintf(L"usage: fuzz_<name> [--rounds <changes per input>] [--verbose] [folder ...]\n"
            L"       fuzz_<name> --make-corpus <folder>\n");
    return tests::kExitUsage;
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    tests::prepareProcess();
    if (argc == 3 && !wcscmp(argv[1], L"--make-corpus")) return makeCorpus(argv[2]);
    std::vector<std::wstring> folders;
    u32 rounds = 400;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view a = argv[i];
        if (a == L"--rounds" && i + 1 < argc)
            rounds = wcstoul(argv[++i], nullptr, 10);
        else if (a == L"--verbose")
            verbose = true;
        else if (a.starts_with(L"-"))
            return usage();
        else
            folders.push_back(fullPath(std::wstring(a)));   // (the build hands the folder over with forward slashes)
    }
    try {
        return replay(folders, rounds, verbose);
    } catch (const tests::Abandoned& e) {   // an input that cannot be read
        wprintf(L"%s\n", e.why.c_str());
        return tests::kExitFailed;
    }
}

#endif
