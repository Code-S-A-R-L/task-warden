// core/buildinfo: what a build calls itself, and when another one may be called older or newer.
#include "core/buildinfo.h"

#include "harness.h"

using namespace tests;

namespace {

constexpr wchar_t kSourcesA[] = L"7f53bece24e5", kSourcesB[] = L"d217b6e53f98";

BuildId build(u32 number, const wchar_t* sources, bool local = false, bool debug = false) {
    BuildId id;
    id.number = number;
    id.local = local;
    id.debug = debug;
    id.sources = sources;
    return id;
}

void testTexts() {
    const auto says = [](const BuildId& id, const wchar_t* text) {
        expect(buildText(id) == text, text, buildText(id));
    };
    says(build(66, kSourcesA), L"build 66");
    says(build(66, kSourcesA, true), L"build 66 + local changes (7f53bece24e5)");
    says(build(66, L"", true), L"build 66 + local changes");
    says(build(66, kSourcesA, false, true), L"build 66, debug");
    says(build(66, kSourcesA, true, true), L"build 66 + local changes (7f53bece24e5), debug");
    says(build(0, L""), L"unnumbered build");
    says(build(0, kSourcesA, true), L"unnumbered build (7f53bece24e5)");
}

void testRelations() {
    using R = BuildRelation;
    const auto is = [](const BuildId& other, const BuildId& mine, R wanted, const wchar_t* what) {
        const R found = compareBuilds(other, mine);
        expect(found == wanted, what, format(L"relation %d instead of %d", (int)found, (int)wanted));
    };
    const BuildId b65 = build(65, kSourcesA), b66 = build(66, kSourcesB);
    is(b66, b66, R::Same, L"the same sources and number are the same build");
    is(build(66, kSourcesB, true), b66, R::Same, L"the same sources are, whatever the numbers say of them");
    is(b65, b66, R::Older, L"of two that were given a number, the lower one is older");
    is(b66, b65, R::Newer, L"and the higher one newer");
    is(build(66, kSourcesA), b66, R::Another, L"one number for two sets of sources: neither older nor newer");
    is(build(65, kSourcesA, true), b66, R::Another, L"a build with local changes is never older");
    is(b65, build(66, kSourcesB, true), R::Another, L"and nothing is older than one");
    is(build(70, kSourcesA, true), b66, R::Another, L"nor is it newer");
    is(build(64, L""), b66, R::Another, L"a copy that does not name its sources cannot be placed");
    is(build(66, L""), build(66, L""), R::Another, L"nor can two of them");
    is(build(0, kSourcesA, true), b66, R::Another, L"nor one without a number");
    is(build(66, kSourcesB, false, true), b66, R::Another, L"a debug build of the same sources is another program");
}

void testThisBuild() {
    const BuildId mine = thisBuild();
    CHECK(mine.number == buildNumber() && mine.sources == buildSources() && buildText() == buildText(mine));
    CHECK(versionText().starts_with(L"" TASKWARDEN_VERSION L" " + buildText()));
    if (mine.sources.empty())
        skip(L"what this build says about others", L"it was not made by build.ps1 and does not know its sources");
    else
        CHECK(buildComparedToThis(mine) == L"the same build");
    // The same number, given to other sources on another computer: the text has to tell them apart.
    BuildId twin = mine;
    twin.sources = mine.sources == kSourcesA ? kSourcesB : kSourcesA;
    const std::wstring said = buildComparedToThis(twin);
    expect(said.starts_with(L"another build: ") && said.find(twin.sources) != std::wstring::npos,
           L"another build of the same number is told apart by its sources", said);
}

void testFiles() {
    BuildId id = build(5, kSourcesA);
    CHECK(!buildOfFile(L"C:\\TaskWardenTest_there_is_no_such_file.exe", id));
    CHECK(!buildOfFile(windowsDir() + L"\\System32\\kernel32.dll", id));   // (somebody else's program)
    CHECK(id.number == 5 && id.sources == kSourcesA);                      // left as it was
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"buildinfo_test",
                    {{L"texts", L"what a build is called", testTexts},
                     {L"relations", L"same, older, newer, another", testRelations},
                     {L"this-build", L"this very program", testThisBuild},
                     {L"files", L"files that are not Task Warden", testFiles}});
}
