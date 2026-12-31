#include "core/buildinfo.h"

#include <winver.h>

#include "build_info.h"   // written by build.ps1 into the build folder
#include "core/fileinfo_peres.h"

// The header that CMake makes up for a build without build.ps1 need not have these.
#ifndef TW_BUILD_LOCAL
#define TW_BUILD_LOCAL 0
#endif
#ifndef TW_BUILD_TOOLS
#define TW_BUILD_TOOLS ""
#endif

namespace tw {

static_assert(TW_BUILD_NUMBER <= 0xFFFF, "The build number no longer fits into the file version (16 bits): buildOfFile "
                                         "and res/version.rc.h need another place for it.");

// ================================================================ this copy
#ifdef TW_DEBUG_BUILD
constexpr bool kDebugBuild = true;
#else
constexpr bool kDebugBuild = false;
#endif

BuildId thisBuild() {
    BuildId id;
    id.number = TW_BUILD_NUMBER;
    id.local = static_cast<bool>(TW_BUILD_LOCAL);
    id.debug = kDebugBuild;
    id.sources = buildSources();
    return id;
}
u32 buildNumber() {
    return TW_BUILD_NUMBER;
}
const wchar_t* buildTime() {
    return L"" TW_BUILD_TIME;
}
const wchar_t* buildSources() {
    return L"" TW_BUILD_SOURCES;
}
const wchar_t* buildConfiguration() {
    return kDebugBuild ? L"Debug" : L"Release";
}
const wchar_t* buildTools() {
    return L"" TW_BUILD_TOOLS;
}
std::wstring buildText() {
    return buildText(thisBuild());
}

std::wstring versionText() {
    const std::wstring s = L"" TASKWARDEN_VERSION L" " + buildText();
    const std::wstring time = buildTime();
    if (time.empty()) return s;
    return s.back() == L')' ? s + L", " + time : s + L" (" + time + L")";
}

// ================================================================ comparing
std::wstring buildText(const BuildId& id) {
    std::wstring s = id.number ? format(L"build %u", id.number) : std::wstring(L"unnumbered build");
    if (id.number && id.local) s += L" + local changes";
    if ((id.local || !id.number) && !id.sources.empty()) s += L" (" + id.sources + L")";
    if (id.debug) s += L", debug";
    return s;
}

BuildRelation compareBuilds(const BuildId& other, const BuildId& mine) {
    // A copy that does not name its sources is known by nothing but a number that anybody's counter
    // may have given it.
    if (other.sources.empty() || mine.sources.empty()) return BuildRelation::Another;
    if (other.sources == mine.sources) return other.debug == mine.debug ? BuildRelation::Same : BuildRelation::Another;
    const bool bothGiven = other.number && !other.local && mine.number && !mine.local;
    // (The same number for other sources: it was given twice, on two computers.)
    if (!bothGiven || other.number == mine.number) return BuildRelation::Another;
    return other.number < mine.number ? BuildRelation::Older : BuildRelation::Newer;
}

std::wstring buildComparedToThis(const BuildId& other) {
    const BuildId mine = thisBuild();
    std::wstring text = buildText(other);
    switch (compareBuilds(other, mine)) {
        case BuildRelation::Same: return L"the same build";
        case BuildRelation::Older: return L"an older build: " + text;
        case BuildRelation::Newer: return L"a newer build: " + text;
        case BuildRelation::Another: break;
    }
    // (A number that was given twice, on two computers: the sources say that these are two builds.)
    if (text == buildText(mine) && !other.sources.empty()) text += L" (" + other.sources + L")";
    return L"another build: " + text;
}

// ================================================================ another copy's version resource
namespace {

// A version resource is a tree of blocks, each {WORD length, WORD valueLength, WORD type, WCHAR
// key[]}, then its value and its children, every part beginning at a multiple of four bytes. The
// lengths are the file's own claims: nothing is read beyond the block around it.
struct VersionBlock {
    std::wstring key;
    size_t value = 0;         // where its value (or, without one, its first child) begins
    size_t valueLength = 0;   // as the file states it: bytes, or characters for text
    size_t end = 0;
};

size_t aligned(size_t at) {
    return (at + 3) & ~size_t(3);
}
// `at` + 2 is within the data
size_t wordAt(const std::vector<u8>& data, size_t at) {
    return data[at] | size_t(data[at + 1]) << 8;
}

// The block that begins at `at`, inside one that ends at `limit` (at most the size of the data).
bool readBlock(const std::vector<u8>& data, size_t at, size_t limit, VersionBlock& block) {
    constexpr size_t kHeader = 3 * sizeof(WORD);
    if (at > limit || limit - at < kHeader) return false;
    const size_t length = wordAt(data, at);
    if (length < kHeader || length > limit - at) return false;
    block.end = at + length;
    block.valueLength = wordAt(data, at + 2);
    block.key.clear();
    size_t p = at + kHeader;
    for (; p + 2 <= block.end; p += 2) {
        const wchar_t c = (wchar_t)wordAt(data, p);
        if (!c) break;
        block.key.push_back(c);
    }
    block.value = std::min(aligned(p + 2), block.end);
    return true;
}

// A text such as "ProductName", from the first language that has it.
std::wstring textNamed(const std::vector<u8>& data, std::wstring_view name) {
    VersionBlock root, info, table, text;
    if (!readBlock(data, 0, data.size(), root)) return {};
    for (size_t i = aligned(root.value + root.valueLength); readBlock(data, i, root.end, info); i = aligned(info.end)) {
        if (info.key != L"StringFileInfo") continue;
        for (size_t t = info.value; readBlock(data, t, info.end, table); t = aligned(table.end)) {
            for (size_t s = table.value; readBlock(data, s, table.end, text); s = aligned(text.end)) {
                if (!equalsI(text.key, name)) continue;
                std::wstring value;
                for (size_t p = text.value; p + 2 <= text.end; p += 2) {
                    const wchar_t c = (wchar_t)wordAt(data, p);
                    if (!c) break;
                    value.push_back(c);
                }
                return value;
            }
        }
    }
    return {};
}

// A fingerprint as build.ps1 writes one; anything else a file may have in that place counts as none.
bool isFingerprint(const std::wstring& text) {
    return !text.empty() && text.size() <= 64 && text.find_first_not_of(L"0123456789abcdef") == std::wstring::npos;
}

}   // namespace

bool buildOfFile(const std::wstring& path, BuildId& id) {
    // (As data only: nothing in the file runs, and no version library is needed.)
    const DataModule module(path);
    const HRSRC found = module ? FindResourceW(module.get(), MAKEINTRESOURCEW(VS_VERSION_INFO), RT_VERSION) : nullptr;
    std::vector<u8> data;
    if (!found || !copyResource(module.get(), found, data)) return false;
    VersionBlock root;
    VS_FIXEDFILEINFO fixed;
    if (!readBlock(data, 0, data.size(), root) || root.key != L"VS_VERSION_INFO") return false;
    if (root.valueLength < sizeof(fixed) || root.end - root.value < sizeof(fixed)) return false;
    memcpy(&fixed, data.data() + root.value, sizeof(fixed));
    if (fixed.dwSignature != VS_FFI_SIGNATURE) return false;
    if (textNamed(data, L"ProductName") != product::kName || textNamed(data, L"CompanyName") != product::kPublisher)
        return false;
    const DWORD flags = fixed.dwFileFlags & fixed.dwFileFlagsMask;
    id = {};
    id.number = LOWORD(fixed.dwFileVersionLS);
    id.local = (flags & VS_FF_PRIVATEBUILD) != 0;   // (what res/version.rc.h sets for a build with a mark)
    id.debug = (flags & VS_FF_DEBUG) != 0;
    if (std::wstring sources = textNamed(data, L"BuildSources"); isFingerprint(sources))
        id.sources = std::move(sources);
    return true;
}

}   // namespace tw
