// Tests for the parts of the installer that can go wrong half way: taking a registered command line
// apart, putting program files in place all together or not at all, and removing them again. The
// files are made up and lie in a folder of the test's own, and the registry is the tests' sandbox. What
// installing does as a whole is tested with the real program, in a sandbox (tools\tests\install-tests.ps1).
//
// Two things are left out on purpose: a program file, and a folder of leftovers, that can only be
// removed when Windows next starts. Asking Windows for that writes into the registry of this computer.
#include "harness.h"

#include "core/install_command.h"
#include "core/install_files.h"
#include "core/install_former.h"
#include "core/install_shortcut.h"
#include "core/product.h"

using namespace tests;

namespace {

std::string textOf(const std::wstring& path) {
    if (!programExists(path)) return "(not there)";
    const std::vector<u8> bytes = readFile(path);
    return std::string(bytes.begin(), bytes.end());
}

// The names of everything in a folder, in order.
std::wstring listOf(const std::wstring& folder) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileW(find, &fd))
        if (fd.cFileName[0] != L'.') names.push_back(fd.cFileName);
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    std::sort(names.begin(), names.end());
    std::wstring all;
    for (const std::wstring& name : names)
        all += (all.empty() ? L"" : L" | ") + name;
    return all;
}

// ---------------------------------------------------------------- command lines
void testCommands() {
    const struct {
        const wchar_t *command, *program, *arguments;
    } cases[] = {
        {L"\"C:\\x y\\app.exe\" --flag \"a b\"", L"C:\\x y\\app.exe", L"--flag \"a b\""},
        {L"\"C:\\x y\\app.exe\"", L"C:\\x y\\app.exe", L""},
        {L"  \"C:\\x y\\app.exe\"   --flag  ", L"C:\\x y\\app.exe", L"--flag"},
        {L"C:\\x y\\app.exe --flag", L"C:\\x y\\app.exe", L"--flag"},
        {L"C:\\x y\\APP.EXE", L"C:\\x y\\APP.EXE", L""},
        // ".exe" in the middle of a name ends nothing
        {L"C:\\a.exe.bak\\b.exe", L"C:\\a.exe.bak\\b.exe", L""},
        {L"C:\\my.exemplar\\run.exe --x", L"C:\\my.exemplar\\run.exe", L"--x"},
        // that is not the program, but what it is told
        {L"cmd /c C:\\x\\taskwarden.exe", L"cmd", L"/c C:\\x\\taskwarden.exe"},
        {L"cmd /c x.exe", L"cmd", L"/c x.exe"},
        {L"notepad file.txt", L"notepad", L"file.txt"},
        {L"notepad", L"notepad", L""},
        {L"C:\\x\\run.exe C:\\y\\other.exe", L"C:\\x\\run.exe", L"C:\\y\\other.exe"},
        {L"\"C:\\never closed.exe --x", L"C:\\never closed.exe --x", L""},
        {L"\"\" x", L"", L"x"},
        {L"\"", L"", L""},
        {L"   ", L"", L""},
        {L"", L"", L""},
    };
    for (const auto& c : cases) {
        const CommandParts parts = splitCommand(c.command);
        expect(parts.program == c.program && parts.arguments == c.arguments, std::wstring(L"taken apart: ") + c.command,
               parts.program + L" | " + parts.arguments);
    }
    // Of any length.
    const std::wstring longTail(100000, L'x');
    CHECK(splitCommand(L"a.exe " + longTail).arguments == longTail && splitCommand(longTail).program == longTail);
}

// ---------------------------------------------------------------- files into place
struct Pair {
    explicit Pair(const TempFolder& folder) : a(folder.file(L"a.exe")), b(folder.file(L"b.exe")) {}
    // New files beside the ones that are there, as the installer makes them.
    std::vector<ProgramFile> staged(const TempFolder& from) const {
        std::vector<ProgramFile> files(2);
        files[0].target = a;
        files[1].target = b;
        for (ProgramFile& f : files) {
            const std::wstring source = from.file(baseName(f.target));
            writeFile(source, "new " + narrow(baseName(f.target)));
            const Handle open(
                CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            const std::wstring problem = stageFile(open.get(), f);
            if (!open || !problem.empty()) abandon(L"a new file could not be laid ready: " + problem);
        }
        return files;
    }
    std::wstring a, b;
};

void testPlacing() {
    const TempFolder source(L"install from");
    {   // nothing there before
        const TempFolder folder(L"install to");
        const Pair pair(folder);
        std::vector<ProgramFile> files = pair.staged(source);
        CHECK(textOf(files[0].staged) == "new a.exe" && !programExists(pair.a));
        const std::wstring problem = placeFiles(files);
        expect(problem.empty() && files[0].placed && files[1].placed && textOf(pair.a) == "new a.exe" &&
                   textOf(pair.b) == "new b.exe",
               L"two files into an empty folder", problem);
        expect(listOf(folder.path()) == L"a.exe | b.exe", L"and nothing beside them", listOf(folder.path()));
    }
    {   // in the place of others
        const TempFolder folder(L"install over");
        const Pair pair(folder);
        writeFile(pair.a, "old a");
        writeFile(pair.b, "old b");
        std::vector<ProgramFile> files = pair.staged(source);
        CHECK(textOf(pair.a) == "old a");   // laid ready is not yet in place
        const std::wstring problem = placeFiles(files);
        expect(problem.empty() && textOf(pair.a) == "new a.exe" && textOf(pair.b) == "new b.exe" && !files[0].oldInUse,
               L"two files in the place of older ones", problem);
        expect(listOf(folder.path()) == L"a.exe | b.exe", L"the older ones are gone", listOf(folder.path()));
    }
    {   // the second cannot be replaced: the first goes back
        const TempFolder folder(L"install held");
        const Pair pair(folder);
        writeFile(pair.a, "old a");
        writeFile(pair.b, "old b");
        std::vector<ProgramFile> files = pair.staged(source);
        {
            // nobody may rename it
            const Handle held(
                CreateFileW(pair.b.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            const std::wstring problem = placeFiles(files);
            expect(held && containsI(problem, L"b.exe") && containsI(problem, L"nothing was changed"),
                   L"a file that is held open is named, and that nothing has changed", problem);
        }
        expect(textOf(pair.a) == "old a" && textOf(pair.b) == "old b" && !files[0].placed && !files[1].placed,
               L"both are what they were", listOf(folder.path()));
        dropStaged(files);
        expect(listOf(folder.path()) == L"a.exe | b.exe", L"and what was laid ready can be taken away again",
               listOf(folder.path()));
        // Once it is free, it works.
        files = pair.staged(source);
        CHECK(placeFiles(files).empty() && textOf(pair.a) == "new a.exe" && textOf(pair.b) == "new b.exe");
    }
    {   // the first had no predecessor: afterwards there is none
        const TempFolder folder(L"install half");
        const Pair pair(folder);
        writeFile(pair.b, "old b");
        std::vector<ProgramFile> files = pair.staged(source);
        const Handle held(
            CreateFileW(pair.b.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(held && !placeFiles(files).empty() && !programExists(pair.a) && textOf(pair.b) == "old b");
    }
    {   // what somebody has put in the place of the copy is not written to
        const TempFolder folder(L"install taken");
        writeFile(folder.file(L"a.exe.new"), "somebody else's");
        writeFile(source.file(L"a.exe"), "new a");
        ProgramFile f;
        f.target = folder.file(L"a.exe");
        const Handle open(CreateFileW(source.file(L"a.exe").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, 0, nullptr));
        const std::wstring problem = stageFile(open.get(), f);
        expect(open && !problem.empty() && f.staged.empty() && textOf(folder.file(L"a.exe.new")) == "somebody else's",
               L"a name that is taken is refused, not overwritten", problem);
        dropStaged({f});
        CHECK(programExists(folder.file(L"a.exe.new")));
    }
}

void testSameFile() {
    const TempFolder folder(L"same");
    const std::wstring one = folder.file(L"one.exe"), copy = folder.file(L"copy.exe"),
                       second = folder.file(L"second name.exe");
    writeFile(one, "the same bytes");
    writeFile(copy, "the same bytes");
    const Handle open(CreateFileW(one.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    CHECK(open && isSameFile(open.get(), one) && isSameFile(open.get(), folder.path() + L"\\.\\ONE.EXE"));
    CHECK(!isSameFile(open.get(), copy) && !isSameFile(open.get(), folder.file(L"missing.exe")) &&
          !isSameFile(nullptr, one));
    if (CreateHardLinkW(second.c_str(), one.c_str(), nullptr))
        CHECK(isSameFile(open.get(), second));
    else
        skip(L"a file with a second name", errorMessage(GetLastError()));
    CHECK(programExists(one) && !programExists(folder.path()) && !programExists(folder.file(L"missing.exe")) &&
          !programExists(L""));
}

// ---------------------------------------------------------------- and away again
void testRemoving() {
    const TempFolder folder(L"remove");
    const std::wstring dir = folder.file(L"Program"), notes = dir + L"\\notes.txt", program = dir + L"\\a.exe";
    CHECK(removeProgramFolder(dir, {L"a.exe"}) == Removal::Gone);   // it was never there
    CreateDirectoryW(dir.c_str(), nullptr);
    writeFile(program, "a program");
    writeFile(notes, "somebody's notes");
    CHECK(removeProgramFile(program) == Removal::Gone && !programExists(program));
    CHECK(removeProgramFile(program) == Removal::Gone);   // twice is no error
    expect(removeProgramFolder(dir, {L"a.exe"}) == Removal::NotOurs && textOf(notes) == "somebody's notes",
           L"a folder with a file of somebody else in it stays, with the file", listOf(dir));
    DeleteFileW(notes.c_str());
    CHECK(removeProgramFolder(dir, {L"a.exe"}) == Removal::Gone && !fileExists(dir));
}

void testSweeping() {
    const TempFolder folder(L"sweep");
    for (const wchar_t* name :
         {L"a.exe", L"a.exe.new", L"A.EXE.OLD-1f2e", L"a.exe.old-01dc7a", L"b.exe.new", L"b.exe.old-5", L"a.exe.old-",
          L"a.exe.old-xyz", L"a.exe.newer", L"ba.exe.new", L"a.exe.old-12.txt"})
        writeFile(folder.file(name), "x");
    CreateDirectoryW(folder.file(L"a.exe.old-77").c_str(), nullptr);   // a folder of such a name is none of ours
    sweepAside(folder.path(), {L"a.exe"});
    expect(listOf(folder.path()) == L"a.exe | a.exe.newer | a.exe.old- | a.exe.old-12.txt | a.exe.old-77 | "
                                    L"a.exe.old-xyz | b.exe.new | b.exe.old-5 | ba.exe.new",
           L"only what earlier installs left of this program is swept away", listOf(folder.path()));
    sweepAside(folder.path(), {L"a.exe", L"b.exe"});
    CHECK(!programExists(folder.file(L"b.exe.new")) && !programExists(folder.file(L"b.exe.old-5")) &&
          programExists(folder.file(L"a.exe")));
    sweepAside(folder.file(L"missing"), {L"a.exe"});   // no folder, no harm
}

// ---------------------------------------------------------------- shortcuts
void testShortcuts() {
    const TempFolder folder(L"links");
    const std::wstring link = folder.file(L"A program.lnk"), target = folder.file(L"a program.exe");
    writeFile(target, "a program");
    if (!haveDll(L"shell32.dll") || !writeShortcut(link, target, L"What it is for"))
        return skip(L"shortcuts", L"the shell of this Windows has none to give");
    expect(equalsI(shortcutTarget(link), target), L"a shortcut starts what it was made for", shortcutTarget(link));
    const std::wstring none = folder.file(L"no shortcut.lnk");
    writeFile(none, "something else");
    CHECK(shortcutTarget(none).empty() && shortcutTarget(folder.file(L"missing.lnk")).empty());
}

// ---------------------------------------------------------------- the installation under the former name
void testFormerInstall() {
    Sandbox::get();
    const TempFolder folder(L"former");
    const std::wstring dir = folder.file(L"Program"), menu = folder.file(L"Menu");
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW(menu.c_str(), nullptr);
    const RegPath entry = reg::machineKey(std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") +
                                          product::kFormerName);
    const ScopeExit tidy{[&] {
        reg::deleteKey(entry);
    }};
    FormerInstall f = findFormerInstall(dir);
    CHECK(!f.found && !f.ours && f.doubt.empty());

    // Another program of that name, installed or only lying there: it is found, not taken for ours, and left alone.
    writeFile(f.gui, "somebody else's program");
    writeFile(f.cli, "and another");
    std::vector<std::wstring> log;
    const auto isLeftAlone = [&](const wchar_t* what) {
        f = findFormerInstall(dir);
        expect(f.found && !f.ours && !f.doubt.empty(), what, f.doubt);
        removeFormerInstall(f, menu, log);
        expect(log.empty() && programExists(f.gui) && programExists(f.cli), std::wstring(what) + L", and left alone",
               listOf(dir));
    };
    isLeftAlone(L"a file of that name without an entry under Apps is in doubt");
    CHECK(reg::writeString(entry, L"DisplayName", product::kFormerName) == ERROR_SUCCESS &&
          reg::writeString(entry, L"Publisher", L"Somebody") == ERROR_SUCCESS);
    isLeftAlone(L"the entry of another publisher is in doubt");
    reg::writeString(entry, L"Publisher", product::kFormerName);
    reg::writeString(entry, L"InstallLocation", L"C:\\Elsewhere");
    reg::writeString(entry, L"UninstallString", L"\"" + f.gui + L"\" --uninstall");
    isLeftAlone(L"an entry for another folder is in doubt");
    reg::writeString(entry, L"InstallLocation", dir);
    isLeftAlone(L"a program that does not say it is this one is in doubt");
    CHECK(reg::keyExists(entry));

    // Removing one that is ours. (Whether these made-up files are is not asked again: that was the finder's part.)
    f.ours = true;
    const std::wstring link = menu + L"\\" + product::kFormerName + L".lnk";
    const bool linked = haveDll(L"shell32.dll") && writeShortcut(link, f.gui, L"");
    removeFormerInstall(f, menu, log);
    expect(!programExists(f.gui) && !programExists(f.cli) && !fileExists(dir) && !reg::keyExists(entry),
           L"the files, their folder and the entry under Apps are removed", log.empty() ? listOf(dir) : log.back());
    if (linked) expect(!programExists(link), L"and the shortcut that started it");
    CHECK(log.size() == 1);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(
        argc, argv, L"install_test",
        {{L"commands", L"a registered command line, taken apart", testCommands},
         {L"placing", L"program files into place, all or none", testPlacing},
         {L"same-file", L"the same file, or one that looks like it", testSameFile},
         {L"removing", L"program files and their folder", testRemoving},
         {L"sweeping", L"what earlier installs left", testSweeping},
         {L"shortcuts", L"what a shortcut starts", testShortcuts},
         {L"former", L"the installation under the former name, and programs that only share it", testFormerInstall}});
}
