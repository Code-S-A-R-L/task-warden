// Tests for the two program files as they are handed out: what is embedded in them, and that nothing of
// the test programs is. (Those two, which are the same but for src/hooks, are looked at for comparison.)
// They are looked at as files and not started. The build that made this test made them as well (see
// CMakeLists.txt, which says where they are).
#include "harness.h"

#include "core/buildinfo.h"
#include "core/fileinfo.h"
#include "hooks/app_args.h"
#include "hooks/cli_options.h"
#include "hooks/program_names.h"

using namespace tests;

#ifndef TW_TEST_GUI_PROGRAM
#define TW_TEST_GUI_PROGRAM ""   // (compiled by itself, to look for errors)
#define TW_TEST_CLI_PROGRAM ""
#define TW_TEST_GUI_TEST_PROGRAM ""
#define TW_TEST_CLI_TEST_PROGRAM ""
#endif

namespace {

const std::wstring& guiProgram() {
    static const std::wstring path = fullPath(L"" TW_TEST_GUI_PROGRAM);
    return path;
}
const std::wstring& cliProgram() {
    static const std::wstring path = fullPath(L"" TW_TEST_CLI_PROGRAM);
    return path;
}

// A program file, mapped to read what is in it.
class ProgramFile {
public:
    explicit ProgramFile(const std::wstring& path)
        : module_(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {
        if (!module_) abandon(L"cannot open \"" + path + L"\": " + errorMessage(GetLastError()));
    }
    ~ProgramFile() { FreeLibrary(module_); }
    ProgramFile(const ProgramFile&) = delete;
    ProgramFile& operator=(const ProgramFile&) = delete;

    std::string resource(const wchar_t* type, const wchar_t* name) const {
        const HRSRC found = FindResourceW(module_, name, type);
        const HGLOBAL loaded = found ? LoadResource(module_, found) : nullptr;
        const void* bytes = loaded ? LockResource(loaded) : nullptr;
        return bytes ? std::string(static_cast<const char*>(bytes), SizeofResource(module_, found)) : std::string();
    }
    // All resources of this type, whatever their number.
    std::vector<std::string> all(const wchar_t* type) const {
        std::vector<std::string> out;
        std::vector<WORD> ids;
        EnumResourceNamesW(
            module_, type,
            [](HMODULE, const wchar_t*, wchar_t* name, LONG_PTR list) -> BOOL {
                reinterpret_cast<std::vector<WORD>*>(list)->push_back(
                    IS_INTRESOURCE(name) ? LOWORD(reinterpret_cast<ULONG_PTR>(name)) : WORD(0));
                return TRUE;
            },
            reinterpret_cast<LONG_PTR>(&ids));
        for (const WORD id : ids)
            out.push_back(id ? resource(type, MAKEINTRESOURCEW(id)) : std::string());
        return out;
    }

private:
    HMODULE module_;
};

// The names of all elements that begin in this XML, without their prefix ("asmv3:"). Comments are no part of it.
std::vector<std::string> elementsOf(const std::string& xml) {
    std::vector<std::string> names;
    for (size_t at = xml.find('<'); at != std::string::npos; at = xml.find('<', at)) {
        if (xml.compare(at, 4, "<!--") == 0) {
            at = xml.find("-->", at);
            if (at == std::string::npos) break;
            continue;
        }
        const size_t end = std::min(xml.find_first_of(" \t\r\n/>", ++at), xml.size());
        std::string name = xml.substr(at, end - at);
        if (const size_t colon = name.find(':'); colon != std::string::npos) name.erase(0, colon + 1);
        if (!name.empty() && name[0] != '?' && name[0] != '!') names.push_back(name);
    }
    return names;
}
std::string withoutComments(std::string xml) {
    for (size_t from = xml.find("<!--"); from != std::string::npos; from = xml.find("<!--", from)) {
        const size_t end = xml.find("-->", from);
        xml.erase(from, end == std::string::npos ? std::string::npos : end + 3 - from);
    }
    return xml;
}

void testManifests() {
    // (first, that this would find one)
    CHECK((elementsOf("<?xml v?><!-- <dependency> --><a><x:dependency y=\"\"/><b></b></a>") ==
           std::vector<std::string>{"a", "dependency", "b"}));
    for (const std::wstring& path : {guiProgram(), cliProgram()}) {
        const ProgramFile file(path);
        // Windows reads the one numbered 1 before the program starts. The windowed program has a second one,
        // which it asks for itself while it runs (ui::ModernControls): that one may name what it likes.
        const std::string atStart = file.resource(RT_MANIFEST, MAKEINTRESOURCEW(1));
        const size_t others = file.all(RT_MANIFEST).size() - (atStart.empty() ? 0 : 1);
        expect(!atStart.empty() && others == (path == guiProgram() ? 1u : 0u),
               path + L" has the manifests it should have", format(L"%zu besides the one read at the start", others));
        for (const std::string& manifest : {atStart}) {
            const std::vector<std::string> elements = elementsOf(manifest);
            const std::string text = withoutComments(manifest);
            const auto says = [&](const std::string& what) {
                return text.find(what) != std::string::npos;
            };
            // Before the first instruction of such a program, Windows has to find the named assembly
            // through its side-by-side machinery (a service process, a store of files and a catalog).
            // With any of that damaged the program does not start at all: "The application has failed to
            // start because its side-by-side configuration is incorrect". This one has to start then.
            expect(std::count(elements.begin(), elements.end(), "dependency") == 0 &&
                       std::count(elements.begin(), elements.end(), "dependentAssembly") == 0,
                   path + L" needs nothing of Windows' side-by-side machinery to start",
                   L"its manifest has a <dependency>");
            if (path == guiProgram()) {
                const std::vector<std::string> later = elementsOf(file.resource(RT_MANIFEST, MAKEINTRESOURCEW(2)));
                expect(std::count(later.begin(), later.end(), "dependentAssembly") == 1,
                       path + L" has the controls of Windows to ask for while it runs");
            }
            // No question at the start, no window of others in reach, and the version filled in.
            expect(says("level=\"asInvoker\"") && says("uiAccess=\"false\"") && !says("requireAdministrator") &&
                       !says("highestAvailable"),
                   path + L" starts with the rights of who starts it");
            expect(says("version=\"" TASKWARDEN_VERSION ".0\"") && text.find('@') == std::string::npos,
                   path + L": its version is in the manifest");
            expect(says("PerMonitorV2") && says("{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"),
                   path + L" is known to work with this Windows and its displays");
        }
    }
}

// The windowed program installs the tw.exe it was made with, and knows it by this. So does each test program.
void testFingerprint() {
    const std::pair<std::wstring, std::wstring> pairs[] = {
        {guiProgram(), cliProgram()}, {fullPath(L"" TW_TEST_GUI_TEST_PROGRAM), fullPath(L"" TW_TEST_CLI_TEST_PROGRAM)}};
    for (const auto& [gui, cli] : pairs) {
        const std::string embedded = ProgramFile(gui).resource(RT_RCDATA, L"TW_CLI_SHA256");
        std::wstring actual;
        CHECK(sha256File(cli, actual) && actual.size() == 64);
        expect(equalsI(widen(embedded), actual), gui + L" carries the SHA-256 of " + baseName(cli),
               widen(embedded) + L", the file has " + actual);
    }
}

// Is this word in the file, as the program would compare with it: with a zero behind it, in either width?
bool contains(const std::vector<u8>& file, const std::wstring& word) {
    const auto has = [&](const void* bytes, size_t size) {
        const u8* const from = static_cast<const u8*>(bytes);
        return std::search(file.begin(), file.end(), std::boyer_moore_horspool_searcher(from, from + size)) !=
               file.end();
    };
    const std::string narrowed = narrow(word);
    return has(word.c_str(), (word.size() + 1) * sizeof(wchar_t)) || has(narrowed.c_str(), narrowed.size() + 1);
}

// Nothing that scripts, sandboxes or breaks the program is in what is handed out: none of the names is there
// that such a thing is asked for by. (The build has looked as well, see res/test_switches.cmake.) That a name
// which is there would be found is shown by the test programs, which have them all.
void testNothingOfTheTests() {
    struct Pair {
        std::wstring handedOut, test;
        std::vector<std::wstring> words;
    } programs[] = {{guiProgram(), fullPath(L"" TW_TEST_GUI_TEST_PROGRAM), app::hooks::testSwitchNames()},
                    {cliProgram(), fullPath(L"" TW_TEST_CLI_TEST_PROGRAM), tw::cli::testOptionNames()}};
    CHECK(programs[0].words.size() > 20 && !programs[1].words.empty());
    // And something that each part of the hooks says or knows, beside the switches: the script, the sandbox.
    programs[0].words.push_back(L"UNKNOWN STEP: ");
    for (Pair& p : programs) {
        p.words.push_back(L"A test copy cannot be restarted as administrator");
        p.words.push_back(L"" TW_TEST_GUI_EXE);
    }
    for (const Pair& p : programs) {
        const std::vector<u8> handedOut = readFile(p.handedOut), test = readFile(p.test);
        CHECK(handedOut.size() > 100'000 && test.size() > 100'000);
        for (const std::wstring& word : p.words) {
            expect(!contains(handedOut, word), baseName(p.handedOut) + L" does not have in it: " + word);
            expect(contains(test, word), baseName(p.test) + L" does",
                   L"so this would not be noticed in the other one: " + word);
        }
    }
}

// The test programs cannot be taken for the others: their files say what they are, in words and with the
// flag Windows has for a special build.
void testMarks() {
    const auto special = [](const std::wstring& path) {
        const std::string version = ProgramFile(path).resource(RT_VERSION, MAKEINTRESOURCEW(VS_VERSION_INFO));
        VS_FIXEDFILEINFO fixed{};
        const DWORD signature = VS_FFI_SIGNATURE;
        const size_t at = version.find(std::string(reinterpret_cast<const char*>(&signature), sizeof(signature)));
        if (at == std::string::npos || version.size() - at < sizeof(fixed)) return false;
        memcpy(&fixed, version.data() + at, sizeof(fixed));
        return (fixed.dwFileFlags & VS_FF_SPECIALBUILD) != 0;
    };
    for (const std::wstring& path : {guiProgram(), cliProgram()}) {
        VersionInfo v;
        CHECK(!special(path) && readVersionInfo(path, v) && !containsI(v.description, L"test") &&
              !containsI(baseName(path), L"test"));
    }
    for (const std::wstring& path : {fullPath(L"" TW_TEST_GUI_TEST_PROGRAM), fullPath(L"" TW_TEST_CLI_TEST_PROGRAM)}) {
        VersionInfo v;
        CHECK(special(path) && readVersionInfo(path, v) && containsI(v.description, L"test program"));
        expect(containsI(baseName(path), L"-test.exe"), path + L" says it in its name");
    }
}

// A copy knows another one by what its version resource says: the number, the mark, the sources.
void testBuilds() {
    const BuildId mine = thisBuild();   // (this test was made with the same build_info.h)
    for (const std::wstring& path : {guiProgram(), cliProgram()}) {
        BuildId id;
        if (!expect(buildOfFile(path, id), path + L" says that it is Task Warden, and which build")) continue;
        // (A build without a number is marked as well: see res/version.rc.h.)
        const bool marked = mine.local || !mine.number;
        expect(id.number == mine.number && id.local == marked && id.debug == mine.debug && id.sources == mine.sources,
               path + L" is the build this test is", buildText(id) + L" from sources '" + id.sources + L"'");
        // Without the fingerprint nobody can tell (see compareBuilds).
        const BuildRelation wanted = mine.sources.empty() ? BuildRelation::Another : BuildRelation::Same;
        expect(compareBuilds(id, mine) == wanted, path + L" is known by its sources", buildComparedToThis(id));
    }
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"programs_test",
                    {{L"manifests", L"what Windows reads before a program starts", testManifests},
                     {L"fingerprint", L"which tw.exe belongs to the windowed program", testFingerprint},
                     {L"builds", L"which build a program file says it is", testBuilds},
                     {L"hooks", L"nothing of the tests is in what is handed out", testNothingOfTheTests},
                     {L"marks", L"the test programs say what they are", testMarks}});
}
