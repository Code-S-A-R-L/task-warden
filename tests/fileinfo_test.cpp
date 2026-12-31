// Tests for core/fileinfo: version resources, signatures, hashes, icons and package logos of files.
//
// What a file should give is known here because the files are made here: copies of this program with
// resources put together byte by byte, whole and damaged. (They end in .dat, so that nobody starts
// one.) Only signatures need files of Windows itself, and those are ones it cannot run without.
// tools\dev\coreprobe.cpp prints the same facts about any file, to look at.
#include "harness.h"
#include "samples.h"

#include "core/fileinfo.h"
#include "core/png.h"

#include <appmodel.h>
#include <bcrypt.h>
#include <objbase.h>

using namespace tests;
using namespace samples;

namespace {

std::wstring system32(const wchar_t* name) {
    return windowsDir() + L"\\System32\\" + name;
}

// ---------------------------------------------------------------- files with resources of our own
struct Resource {
    LPCWSTR type;
    WORD id;
    Bytes data;
};

// A program file with exactly these resources.
std::wstring makeProgram(const TempFolder& folder, const std::wstring& name, const std::vector<Resource>& resources) {
    const std::wstring path = folder.file(name + L".dat");
    writeFile(path, readFile(exePath()));
    const HANDLE update = BeginUpdateResourceW(path.c_str(), TRUE);
    bool ok = update != nullptr;
    for (const Resource& r : resources) {
        Bytes data = r.data;
        ok = ok && UpdateResourceW(update, r.type, MAKEINTRESOURCEW(r.id), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                                   data.data(), static_cast<DWORD>(data.size()));
    }
    if (update && !EndUpdateResourceW(update, !ok)) ok = false;
    if (!ok) abandon(L"cannot give " + path + L" its resources: " + errorMessage(GetLastError()));
    return path;
}

// Where in the file a resource ended up, so that it can be overwritten in place.
size_t placeOf(const std::wstring& path, const Bytes& resource) {
    const Bytes file = readFile(path);
    const auto at = std::search(file.begin(), file.end(), resource.begin(), resource.end());
    if (at == file.end()) abandon(L"the resource is not in " + path);
    return static_cast<size_t>(at - file.begin());
}
void overwrite(const std::wstring& path, size_t at, const Bytes& with) {
    const Handle f(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(at);
    DWORD written = 0;
    if (!f || !SetFilePointerEx(f.get(), position, nullptr, FILE_BEGIN) ||
        !WriteFile(f.get(), with.data(), static_cast<DWORD>(with.size()), &written, nullptr) || written != with.size())
        abandon(L"cannot change " + path + L": " + errorMessage(GetLastError()));
}

// ---------------------------------------------------------------- version resources
void testVersion() {
    const TempFolder folder(L"version");
    VersionSpec spec;
    spec.strings = kStrings;
    const auto read = [&](const wchar_t* name, const VersionSpec& s) {
        VersionInfo v;
        expect(readVersionInfo(makeProgram(folder, name, {{RT_VERSION, VS_VERSION_INFO, versionBlock(s)}}), v),
               std::wstring(name) + L": the version resource is read");
        return v;
    };
    const VersionInfo v = read(L"plain", spec);
    CHECK(v.company == L"Example S\u00E0rl" && v.description == L"A file for tests" &&
          v.copyright == L"\u00A9 nobody" && v.originalName == L"example.exe" && v.productName == L"Examples");
    CHECK(v.fileVersion == L"1.2.3.4" && v.productVersion == L"5.6.7.8");   // the numbers, not the texts

    // Texts in another language than the declared one, or with none declared.
    spec.table = L"040C04B0";
    spec.translation.reset();
    CHECK(read(L"no translation", spec).description == L"A file for tests");
    spec.translation = 0x04E40407;   // names a table that is not there
    CHECK(read(L"wrong translation", spec).company == L"Example S\u00E0rl");
    // The author filled in the texts only.
    spec.file = spec.product = {0, 0, 0, 0};
    spec.strings = {{L"FileVersion", L"1, 2, 0, 5"}, {L"ProductVersion", L"101.7 (release/branch, build details)"}};
    const VersionInfo texts = read(L"texts only", spec);
    expect(texts.fileVersion == L"1.2.0.5" && texts.productVersion == L"101.7", L"versions given as text are tidied up",
           texts.fileVersion + L", " + texts.productVersion);
    // And one with numbers only.
    const VersionInfo numbers = read(L"numbers only", VersionSpec{});
    CHECK(numbers.fileVersion == L"1.2.3.4" && numbers.company.empty() && numbers.description.empty());

    VersionInfo stale;
    stale.company = L"stale";
    CHECK(!readVersionInfo(makeProgram(folder, L"none", {}), stale) && stale.company.empty() &&
          stale.fileVersion.empty());
    writeFile(folder.file(L"text.dat"), "not a program");
    CHECK(!readVersionInfo(folder.file(L"text.dat"), stale) && !readVersionInfo(folder.file(L"missing.dat"), stale) &&
          !readVersionInfo(folder.path(), stale) && !readVersionInfo(L"", stale));

    // One that Windows ships: its texts come out of the language file beside it.
    VersionInfo kernel;
    CHECK(readVersionInfo(system32(L"kernel32.dll"), kernel) && !kernel.description.empty() &&
          !kernel.company.empty() && split(kernel.fileVersion, L'.').size() == 4);
}

// The resource of a program somebody made to confuse whoever reads it.
void testDamagedVersion() {
    const TempFolder folder(L"version");
    VersionSpec spec;
    spec.strings = kStrings;
    const Bytes good = versionBlock(spec);
    const std::wstring path = makeProgram(folder, L"damaged", {{RT_VERSION, VS_VERSION_INFO, good}});
    const size_t at = placeOf(path, good);
    // Whatever is given back was in the block: no text can be longer than it.
    const auto sane = [&](const VersionInfo& v) {
        return std::max({v.description.size(), v.company.size(), v.productName.size(), v.fileVersion.size(),
                         v.productVersion.size(), v.originalName.size(), v.copyright.size()}) *
                   2 <=
               good.size();
    };
    const auto find = [&](const wchar_t* key) {   // the start of the block with this key
        const auto* p = reinterpret_cast<const u8*>(key);
        return static_cast<size_t>(std::search(good.begin(), good.end(), p, p + wcslen(key) * 2) - good.begin()) - 6;
    };
    const struct {
        const wchar_t* what;
        size_t offset;
        std::vector<u16> values;
    } cases[] = {
        {L"the whole block says it is empty", 0, {0}},
        {L"the whole block says it is 64 KB long", 0, {0xFFFF}},
        {L"the whole block ends in the middle of its header", 0, {4}},
        {L"the fixed part says it is 64 KB long", 2, {0xFFFF}},
        {L"the text part says it is empty", find(L"StringFileInfo"), {0}},
        {L"the text part says it is 64 KB long", find(L"StringFileInfo"), {0xFFFF}},
        {L"the table says it is empty", find(L"040904B0"), {0}},
        {L"the table says it is 64 KB long", find(L"040904B0"), {0xFFFF}},
        {L"a text says it is empty", find(L"CompanyName"), {0}},
        {L"a text and its value say they are 64 KB long", find(L"CompanyName"), {0xFFFF, 0xFFFF}},
        {L"the value of a text says it is 32 KB long", find(L"FileDescription") + 2, {0x7FFF}},
        {L"the translation says it is one byte long", find(L"Translation") + 2, {1}},
        {L"the translation says it is 64 KB long", find(L"Translation"), {0xFFFF, 0xFFFF}},
    };
    for (const auto& c : cases) {
        Bytes bad = good;
        for (size_t i = 0; i < c.values.size(); ++i)
            memcpy(&bad[c.offset + i * 2], &c.values[i], 2);
        overwrite(path, at, bad);
        VersionInfo v;
        const bool ok = readVersionInfo(path, v);
        expect(ok ? sane(v) : v.company.empty() && v.description.empty(),
               std::wstring(c.what) + L": nothing is read that is not there", v.company + L" | " + v.description);
    }
    {   // no text has an end
        Bytes bad = good;
        for (size_t i = find(L"CompanyName"); i + 1 < find(L"VarFileInfo"); i += 2)
            if (!bad[i] && !bad[i + 1]) bad[i] = 'x';
        overwrite(path, at, bad);
        VersionInfo v;
        readVersionInfo(path, v);
        CHECK(sane(v));
    }
    Random random(7);
    int wrong = 0;
    for (int round = 0; round < 1500; ++round) {
        Bytes bad = good;
        for (u32 n = 1 + random.below(6); n > 0; --n)
            bad[random.below(static_cast<u32>(bad.size()))] =
                random.below(3) ? random.byte() : static_cast<u8>(random.below(2) * 255);
        overwrite(path, at, bad);
        VersionInfo v;
        readVersionInfo(path, v);
        wrong += !sane(v);
    }
    CHECK(wrong == 0);
}

// ---------------------------------------------------------------- icons
// Every pixel is different from its neighbours in both directions, a corner is transparent and one
// pixel half so: a picture that is upside down, mirrored, has its colours swapped or is another size
// does not pass for it.
Pixel pattern16(int x, int y) {
    if (x < 5 && y < 3) return {};
    if (x == 15 && y == 15) return {200, 100, 40, 128};
    return {static_cast<u8>(x * 16), static_cast<u8>(y * 16), static_cast<u8>(255 - x * 3 - y * 5), 255};
}
Pixel pattern32(int x, int y) {
    if (x > 24 && y > 20) return {};
    return {static_cast<u8>(y * 8), static_cast<u8>(255 - x * 7), static_cast<u8>(x * 3 + y * 2), 255};
}

std::wstring makeProgramWithIcon(const TempFolder& folder, const std::wstring& name, const std::vector<Frame>& frames) {
    std::vector<Resource> resources{{RT_GROUP_ICON, 1, iconDirectory(frames, false)}};
    for (size_t i = 0; i < frames.size(); ++i)
        resources.push_back({RT_ICON, static_cast<WORD>(i + 1), frames[i].data});
    return makeProgram(folder, name, resources);
}

void checkPicture(const std::wstring& what, const std::wstring& path, int size, const Picture& wanted,
                  const std::source_location& at = std::source_location::current()) {
    IconPixels px;
    if (!expect(loadFileIcon(path, size, px) && px.w == size && px.h == size &&
                    px.bgra.size() == static_cast<size_t>(size) * size * 4,
                what + L": there is an icon of the size asked for", {}, at))
        return;
    int wrong = 0;
    std::wstring first;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const Pixel p = wanted(x, y);
            const u8* got = &px.bgra[(static_cast<size_t>(y) * size + x) * 4];
            const auto near2 = [&](u8 value, u8 straight) {   // half-transparent pixels go through a rounding or two
                const int want = (straight * p.a + 127) / 255;
                return std::abs(value - want) <= (p.a == 255 || !p.a ? 0 : 2);
            };
            if (near2(got[0], p.b) && near2(got[1], p.g) && near2(got[2], p.r) && got[3] == p.a) continue;
            if (!wrong++)
                first = format(L"at %d,%d: b=%u g=%u r=%u a=%u, made from b=%u g=%u r=%u a=%u", x, y, got[0], got[1],
                               got[2], got[3], p.b, p.g, p.r, p.a);
        }
    expect(wrong == 0, what + L": it is the picture that was put in",
           format(L"%d of %d pixels differ, first ", wrong, size * size) + first, at);
}

void testIcons() {
    const TempFolder folder(L"icons");
    const std::vector<Frame> frames{{16, iconFrame(16, pattern16)}, {32, iconFrame(32, pattern32)}};
    const std::wstring program = makeProgramWithIcon(folder, L"two pictures", frames);
    checkPicture(L"a program, 16 pixels", program, 16, pattern16);
    checkPicture(L"a program, 32 pixels", program, 32, pattern32);
    const std::wstring icon = folder.file(L"two pictures.ico");
    writeFile(icon, iconDirectory(frames, true));
    if (isElevated()) {   // (what is not a program goes to a decoder of Windows, and not with these rights)
        IconPixels px;
        CHECK(!loadFileIcon(icon, 16, px) && px.bgra.empty());
    } else {
        checkPicture(L"an .ico file, 16 pixels", icon, 16, pattern16);
        checkPicture(L"an .ico file, 32 pixels", icon, 32, pattern32);
    }
    // A picture stored as a PNG file is read by this program's own reader.
    std::vector<u32> px32(32 * 32);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
            px32[static_cast<size_t>(y) * 32 + x] = static_cast<u32>(x * 8) << 16 | static_cast<u32>(y * 8) << 8 | 77u;
    Bytes png;
    if (CHECK(pngEncode(px32.data(), 32, 32, 32, png)))
        checkPicture(L"a picture in PNG form", makeProgramWithIcon(folder, L"png", {{32, png}}), 32,
                     [](int x, int y) { return Pixel{77, static_cast<u8>(y * 8), static_cast<u8>(x * 8), 255}; });
    // When the one that suits best is no picture at all, the next best is taken.
    checkPicture(L"the first of two is damaged",
                 makeProgramWithIcon(
                     folder, L"one of two",
                     {{16, Bytes(100, 1)}, {32, iconFrame(32, [](int x, int y) { return pattern16(x / 2, y / 2); })}}),
                 16, pattern16);
    // Twice the size, every pixel four times: made smaller by averaging, it is the small picture.
    checkPicture(L"a large picture made smaller",
                 makeProgramWithIcon(folder, L"large",
                                     {{32, iconFrame(32, [](int x, int y) { return pattern16(x / 2, y / 2); })}}),
                 16, pattern16);

    // Which picture is taken for a size that was not drawn: the next larger one, else the largest.
    const Pixel red{0, 0, 255, 255}, green{0, 255, 0, 255};
    const std::wstring choice = makeProgramWithIcon(
        folder, L"choice",
        {{32, iconFrame(32, [&](int, int) { return green; })}, {16, iconFrame(16, [&](int, int) { return red; })}});
    checkPicture(L"size 12 comes from 16", choice, 12, [&](int, int) { return red; });
    checkPicture(L"size 16 comes from 16", choice, 16, [&](int, int) { return red; });
    checkPicture(L"size 20 comes from 32", choice, 20, [&](int, int) { return green; });
    checkPicture(L"size 48 comes from 32", choice, 48, [&](int, int) { return green; });

    IconPixels px;
    CHECK(!loadFileIcon(makeProgram(folder, L"no icon", {}), 32, px) && px.w == 0 && px.bgra.empty());
    writeFile(folder.file(L"text.dat"), "not a program");
    CHECK(!loadFileIcon(folder.file(L"text.dat"), 32, px) && !loadFileIcon(folder.file(L"missing.dat"), 32, px) &&
          !loadFileIcon(L"", 32, px) && !loadFileIcon(folder.path(), 32, px));
    for (const int size : {0, -5, INT_MIN, INT_MAX})
        expect(!loadFileIcon(program, size, px) && px.bgra.empty(), format(L"a size of %d is refused", size));
}

// Premultiplied, of the right size, with something to see.
bool plausible(const IconPixels& p, int size) {
    if (p.w != size || p.h != size || p.bgra.size() != static_cast<size_t>(size) * size * 4) return false;
    bool visible = false;
    for (size_t i = 0; i < p.bgra.size(); i += 4) {
        const u8 a = p.bgra[i + 3];
        if (p.bgra[i] > a || p.bgra[i + 1] > a || p.bgra[i + 2] > a) return false;
        visible |= a != 0;
    }
    return visible;
}

void testWindowsIcons() {
    IconPixels px;
    for (const int size : {16, 20, 24, 32, 48, 64, 256}) {
        expect(loadFileIcon(system32(L"cmd.exe"), size, px) && plausible(px, size),
               format(L"the icon of cmd.exe at %d pixels", size));
        expect(loadDefaultAppIcon(size, px) && plausible(px, size),
               format(L"the icon for programs without one at %d pixels", size));
    }
    CHECK(!loadDefaultAppIcon(0, px) && !loadDefaultAppIcon(-1, px));
}

void testDamagedIcons() {
    const TempFolder folder(L"icons");
    const Bytes good = iconFrame(16, pattern16);
    const std::vector<Frame> frames{{16, good}};
    const Bytes directory = iconDirectory(frames, false);
    const std::wstring path = makeProgramWithIcon(folder, L"damaged", frames);
    const size_t directoryAt = placeOf(path, directory), frameAt = placeOf(path, good);
    const auto refusedOrWhole = [&](int size) {
        IconPixels px;
        return loadFileIcon(path, size, px)
                   ? px.w == size && px.h == size && px.bgra.size() == static_cast<size_t>(size) * size * 4
                   : px.bgra.empty();
    };
    const struct {
        const wchar_t* what;
        size_t offset;
        u16 value;
    } cases[] = {{L"65535 pictures", 4, 0xFFFF},
                 {L"no pictures", 4, 0},
                 {L"not an icon but a cursor", 2, 2},
                 {L"a picture of 4 GB", 6 + 10, 0xFFFF},
                 {L"a picture that is not there", 6 + 12, 77}};
    for (const auto& c : cases) {
        Bytes bad = directory;
        memcpy(&bad[c.offset], &c.value, 2);
        overwrite(path, directoryAt, bad);
        expect(refusedOrWhole(16) && refusedOrWhole(32), std::wstring(L"a directory that says: ") + c.what);
    }
    overwrite(path, directoryAt, directory);
    for (const LONG size : {0L, -16L, 0x7FFFFFFFL, LONG(0x80000000), 100000L}) {
        Bytes bad = good;
        memcpy(&bad[offsetof(BITMAPINFOHEADER, biWidth)], &size, 4);
        memcpy(&bad[offsetof(BITMAPINFOHEADER, biHeight)], &size, 4);
        overwrite(path, frameAt, bad);
        expect(refusedOrWhole(16), format(L"a picture that says it is %ld pixels wide and high", size));
    }
    // Random damage. A virus scanner reads the file again each time it has changed, which can take a tenth of
    // a second: as many rounds as fit into a minute, and not fewer than a hundred. (The same damage is tried
    // millions of times on the resource in memory: tests/fuzz/fuzz_icon.cpp.)
    constexpr int kMostRounds = 1500, kLeastRounds = 100;
    constexpr double kSeconds = 60;
    const double began = monotonicSeconds();
    Random random(8);
    int wrong = 0, round = 0;
    for (; round < kMostRounds && (round < kLeastRounds || monotonicSeconds() - began < kSeconds); ++round) {
        Bytes badDirectory = directory, badFrame = good;
        if (round % 2) badDirectory[random.below(static_cast<u32>(directory.size()))] = random.byte();
        for (u32 n = random.below(4); n > 0; --n)
            badFrame[random.below(sizeof(BITMAPINFOHEADER))] = random.byte();
        overwrite(path, directoryAt, badDirectory);
        overwrite(path, frameAt, badFrame);
        wrong += !refusedOrWhole(round % 3 ? 16 : 24);
    }
    expect(wrong == 0, L"random damage is refused or gives a whole picture",
           format(L"%d wrong in %d rounds", wrong, round));
}

// ---------------------------------------------------------------- hashes
std::wstring sha256(const Bytes& data) {
    u8 digest[32] = {};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<u8*>(data.data()),
                                   static_cast<ULONG>(data.size()), digest, sizeof(digest))))
        abandon(L"no SHA-256 to compare with");
    std::wstring hex;
    for (const u8 v : digest)
        hex += format(L"%02x", v);
    return hex;
}

void testHash() {
    const TempFolder folder(L"hash");
    std::wstring hex;
    // Known answers, from the standard.
    const struct {
        const wchar_t* what;
        std::string content;
        const wchar_t* hash;
    } known[] = {{L"nothing", "", L"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
                 {L"abc", "abc", L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
                 {L"a million times the letter a", std::string(1000000, 'a'),
                  L"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}};
    for (const auto& k : known) {
        writeFile(folder.file(L"known.dat"), k.content);
        expect(sha256File(folder.file(L"known.dat"), hex) && hex == k.hash, std::wstring(L"the hash of ") + k.what,
               hex);
    }
    // Lengths around the pieces a file is read in, whatever size those have, against a hash of the whole in one go.
    Random random(9);
    for (const size_t size : {size_t(4095), size_t(4097), size_t(65535), size_t(65536), size_t(65537),
                              (size_t(1) << 20) - 1, size_t(1) << 20, (size_t(1) << 20) + 1, (size_t(3) << 20) + 17}) {
        Bytes data(size);
        for (u8& v : data)
            v = random.byte();
        writeFile(folder.file(L"data.dat"), data);
        expect(sha256File(folder.file(L"data.dat"), hex) && hex == sha256(data), format(L"the hash of %zu bytes", size),
               hex);
    }
    // Told how far it is, and stopped.
    u64 last = 0;
    bool forward = true;
    CHECK(sha256File(folder.file(L"data.dat"), hex,
                     [&](u64 done, u64 size) {
                         forward &= done >= last && done <= size && size == (3u << 20) + 17;
                         last = done;
                         return true;
                     }) &&
          forward && last > 0);
    CHECK(!sha256File(folder.file(L"data.dat"), hex, [](u64, u64) { return false; }) && hex.empty());

    hex = L"stale";
    CHECK(!sha256File(folder.file(L"missing.dat"), hex) && hex.empty());
    CHECK(!sha256File(L"", hex) && !sha256File(folder.path(), hex));
    const Handle locked(
        CreateFileW(folder.file(L"known.dat").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    CHECK(locked && !sha256File(folder.file(L"known.dat"), hex) && hex.empty());   // somebody has it for himself
}

// ---------------------------------------------------------------- signatures
struct CertificateTable {
    size_t directory = 0;       // where the header says where it is
    u32 offset = 0, size = 0;   // 0: the file has none
};
// Where a program file keeps its embedded signature, read independently of the code under test.
CertificateTable certificateTable(const Bytes& file) {
    const auto rd = [&](size_t at, size_t n) {
        u32 v = 0;
        if (at + n > file.size()) abandon(L"not a whole program file");
        memcpy(&v, &file[at], n);
        return v;
    };
    const size_t nt = rd(0x3C, 4), optional = nt + 24;
    if (rd(nt, 4) != IMAGE_NT_SIGNATURE) abandon(L"not a program file");
    CertificateTable t;
    t.directory =
        optional + (rd(optional, 2) == IMAGE_NT_OPTIONAL_HDR64_MAGIC ? 112 : 96) + IMAGE_DIRECTORY_ENTRY_SECURITY * 8;
    t.offset = rd(t.directory, 4);
    t.size = rd(t.directory + 4, 4);
    return t;
}

const wchar_t* stateName(SignState s) {
    switch (s) {
        case SignState::Unknown: return L"Unknown";
        case SignState::Valid: return L"Valid";
        case SignState::Unsigned: return L"Unsigned";
        case SignState::Invalid: return L"Invalid";
        case SignState::Error: return L"Error";
    }
    return L"?";
}
std::wstring textOf(const SignatureInfo& s) {
    return std::wstring(stateName(s.state)) + L", \"" + s.signer + L"\"" + (s.catalogSigned ? L", by catalogue" : L"");
}

// Programs that Windows cannot run without, some with a signature inside and some that are listed in
// a catalogue. Which is which has changed between versions, so it is looked up.
std::wstring windowsProgram(bool embedded) {
    for (const wchar_t* name : {L"svchost.exe", L"services.exe", L"smss.exe", L"csrss.exe", L"lsass.exe",
                                L"ntoskrnl.exe", L"cmd.exe", L"conhost.exe", L"rundll32.exe", L"reg.exe", L"find.exe"})
        if (fileExists(system32(name)) && (certificateTable(readFile(system32(name))).size != 0) == embedded)
            return system32(name);
    abandon(embedded ? L"no program of Windows has an embedded signature"
                     : L"no program of Windows is without an embedded signature");
}

void testEmbeddedSignature() {
    const TempFolder folder(L"signed");
    const std::wstring donor = windowsProgram(true);
    const Bytes whole = readFile(donor);
    const CertificateTable table = certificateTable(whole);
    note(L"%s: signature of %u bytes at %u of %zu", donor.c_str(), table.size, table.offset, whole.size());
    if (!CHECK(table.offset > 0x400 && table.offset < whole.size() && table.size <= whole.size() - table.offset))
        return;

    const SignatureInfo original = verifySignature(donor);
    if (!expect(original.state == SignState::Valid && !original.signer.empty() && original.thumbprint.size() == 64,
                L"a program of Windows is validly signed", textOf(original)))
        return;
    const std::wstring copy = folder.file(L"copy.dat");
    writeFile(copy, whole);
    const SignatureInfo copied = verifySignature(copy);
    expect(copied.state == SignState::Valid && sameSigner(copied, original) && copied.signer == original.signer,
           L"a copy is as validly signed", textOf(copied));

    // Changed anywhere, it is not. (One byte in the middle of the program itself.)
    Bytes changed = whole;
    changed[table.offset / 2] ^= 0x55;
    writeFile(folder.file(L"changed.dat"), changed);
    const SignatureInfo broken = verifySignature(folder.file(L"changed.dat"));
    expect(broken.state == SignState::Invalid && !broken.catalogSigned && !sameSigner(broken, original),
           L"with one byte changed the signature is invalid", textOf(broken));
    // The signature runs off the end of the file.
    writeFile(folder.file(L"cut.dat"),
              Bytes(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(table.offset + table.size / 2)));
    const SignatureInfo cut = verifySignature(folder.file(L"cut.dat"));
    expect(cut.state == SignState::Invalid, L"with half of the signature missing it is invalid", textOf(cut));
    // The signature of a whole program under another one.
    Bytes other = readFile(exePath());
    const CertificateTable place = certificateTable(other);
    while (other.size() % 8)
        other.push_back(0);
    const u32 where[2] = {static_cast<u32>(other.size()), table.size};
    memcpy(&other[place.directory], where, sizeof(where));
    other.insert(other.end(), whole.begin() + table.offset,
                 whole.begin() + static_cast<ptrdiff_t>(table.offset + table.size));
    writeFile(folder.file(L"borrowed.dat"), other);
    const SignatureInfo borrowed = verifySignature(folder.file(L"borrowed.dat"));
    expect(borrowed.state == SignState::Invalid && !sameSigner(borrowed, original),
           L"a signature taken from another program is invalid", textOf(borrowed));

    // Through a handle: the same answer, and the handle is left as it was.
    const Handle file(CreateFileW(copy.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    SetFilePointer(file.get(), 1234, nullptr, FILE_BEGIN);
    const SignatureInfo held = verifySignature(file.get(), copy);
    expect(file && held.state == SignState::Valid && sameSigner(held, original) &&
               SetFilePointer(file.get(), 0, nullptr, FILE_CURRENT) == 1234,
           L"a file that is held open gives the same", textOf(held));
    VerifyOptions stop;
    stop.cancelled = [] {
        return true;
    };
    CHECK(verifySignature(copy, stop).state == SignState::Error);
}

void testCatalogSignature() {
    const TempFolder folder(L"catalogue");
    const std::wstring donor = windowsProgram(false);
    CatalogCache catalogs;
    VerifyOptions options;
    options.catalogs = &catalogs;
    const SignatureInfo original = verifySignature(donor, options);
    if (!expect(original.state == SignState::Valid && original.catalogSigned && !original.signer.empty(),
                donor + L" is signed through a catalogue", textOf(original)))
        return;
    CHECK(catalogs.size() > 0);
    const SignatureInfo again = verifySignature(donor, options);   // the catalogue is known by now
    CHECK(again.state == SignState::Valid && again.catalogSigned && sameSigner(again, original) &&
          again.signer == original.signer);
    // It goes by what is in the file, not by where it lies.
    Bytes bytes = readFile(donor);
    writeFile(folder.file(L"copy.dat"), bytes);
    const SignatureInfo copied = verifySignature(folder.file(L"copy.dat"), options);
    expect(copied.state == SignState::Valid && copied.catalogSigned && sameSigner(copied, original),
           L"a copy is as validly signed", textOf(copied));
    bytes[bytes.size() / 2] ^= 0x55;
    writeFile(folder.file(L"changed.dat"), bytes);
    const SignatureInfo changed = verifySignature(folder.file(L"changed.dat"), options);
    expect(changed.state == SignState::Unsigned && !changed.catalogSigned && changed.signer.empty(),
           L"with one byte changed no catalogue knows it", textOf(changed));
}

void testUnsigned() {
    const TempFolder folder(L"unsigned");
    const SignatureInfo mine = verifySignature(exePath());
    expect(mine.state == SignState::Unsigned && mine.signer.empty() && !mine.catalogSigned,
           L"this program is not signed", textOf(mine));
    writeFile(folder.file(L"text.dat"), "not a program");
    CHECK(verifySignature(folder.file(L"text.dat")).state == SignState::Unsigned);
    CHECK(verifySignature(folder.file(L"missing.dat")).state == SignState::Error &&
          verifySignature(L"").state == SignState::Error && verifySignature(folder.path()).state == SignState::Error);
    CHECK(!sameSigner(mine, mine));   // two files without a signature have no signer in common

    // Program files whose headers lie about the signature, or about themselves: never "signed".
    const Bytes good = readFile(exePath());
    const CertificateTable table = certificateTable(good);
    const u32 size = static_cast<u32>(good.size());
    const auto withDirectory = [&](u32 offset, u32 length) {
        Bytes b = good;
        const u32 v[2] = {offset, length};
        memcpy(&b[table.directory], v, sizeof(v));
        return b;
    };
    const auto withWord = [&](size_t at, u32 v) {
        Bytes b = good;
        memcpy(&b[at], &v, 4);
        return b;
    };
    const auto first = [&](size_t n) {
        return Bytes(good.begin(), good.begin() + static_cast<ptrdiff_t>(n));
    };
    const std::pair<const wchar_t*, Bytes> files[] = {
        {L"a signature beyond the end", withDirectory(0xFFFFFFF0, 0xFFFFFFFF)},
        {L"a signature that starts at the end", withDirectory(size, 4096)},
        {L"a signature in the last eight bytes", withDirectory(size - 8, 8)},
        {L"a signature over the headers", withDirectory(8, size - 8)},
        {L"no directories at all", withWord(table.directory - IMAGE_DIRECTORY_ENTRY_SECURITY * 8 - 4, 0)},
        {L"four billion directories", withWord(table.directory - IMAGE_DIRECTORY_ENTRY_SECURITY * 8 - 4, 0xFFFFFFFF)},
        {L"headers beyond the end", withWord(0x3C, 0x7FFFFFF0)},
        {L"headers before the start", withWord(0x3C, 0xFFFFFFF0)},
        {L"headers that overlap", withWord(0x3C, 4)},
        {L"one byte", first(1)},
        {L"63 bytes", first(63)},
        {L"64 bytes", first(64)},
        {L"half of its headers", first(table.directory)},
        {L"its headers only", first(1024)}};
    for (const auto& [what, bytes] : files) {
        writeFile(folder.file(L"odd.dat"), bytes);
        const SignatureInfo s = verifySignature(folder.file(L"odd.dat"));
        expect(s.state == SignState::Unsigned || s.state == SignState::Invalid || s.state == SignState::Error,
               std::wstring(L"a program file with ") + what + L" is not taken for signed", textOf(s));
        VersionInfo v;
        IconPixels px;
        readVersionInfo(folder.file(L"odd.dat"), v);   // (nor does it upset the readers of its resources)
        loadFileIcon(folder.file(L"odd.dat"), 16, px);
    }
}

// ---------------------------------------------------------------- logos of packaged apps
constexpr wchar_t kCalculatorFamily[] = L"Microsoft.WindowsCalculator_8wekyb3d8bbwe";
constexpr wchar_t kNoSuchPackage[] = L"No.Such.Package_1.0.0.0_x64__0000000000000";

std::wstring packageOfFamily(const wchar_t* family) {
    UINT32 count = 0, length = 0;
    const UINT32 which = PACKAGE_FILTER_HEAD | PACKAGE_FILTER_DIRECT;
    if (FindPackagesByPackageFamily(family, which, &count, nullptr, &length, nullptr, nullptr) !=
            ERROR_INSUFFICIENT_BUFFER ||
        !count)
        return {};
    std::vector<PWSTR> names(count);
    std::vector<wchar_t> buffer(length);
    if (FindPackagesByPackageFamily(family, which, &count, names.data(), &length, buffer.data(), nullptr) !=
            ERROR_SUCCESS ||
        !count)
        return {};
    return names[0];
}

void testLogos() {
    const std::wstring none;   // no application in particular: the first
    PackageLogo logo;
    CHECK(!loadPackageLogo(kNoSuchPackage, none, 32, logo) && logo.image.bgra.empty());
    CHECK(!loadPackageLogo(L"", none, 32, logo) && !loadPackageLogo(L"..\\..\\Windows", none, 32, logo) &&
          !loadPackageLogo(std::wstring(5000, L'x'), none, 32, logo));
    int tested = 0;
    for (const wchar_t* family :
         {kCalculatorFamily, L"Microsoft.WindowsNotepad_8wekyb3d8bbwe", L"Microsoft.WindowsTerminal_8wekyb3d8bbwe",
          L"Microsoft.WindowsStore_8wekyb3d8bbwe", L"Microsoft.Paint_8wekyb3d8bbwe"}) {
        const std::wstring package = packageOfFamily(family);
        if (package.empty()) continue;
        ++tested;
        for (const int size : {16, 24, 32, 48})
            expect(loadPackageLogo(package, none, size, logo) && plausible(logo.image, size) &&
                       logo.wantsPlate != logo.original.bgra.empty(),
                   package + format(L" has a logo at %d pixels", size));
        CHECK(!loadPackageLogo(package, none, 0, logo) && !loadPackageLogo(package, none, -1, logo));
    }
    if (!tested) skip(L"logos of installed packages", L"none of the five looked for is installed");
}

// Making pictures smaller and larger, and fitting them into a square.
void testResizing() {
    IconPixels img;
    img.w = img.h = 4;
    img.bgra.assign(64, 0);
    // Four quarters of one colour each; half the pixels of the last one are transparent.
    const u8 quarter[4][4] = {{10, 20, 30, 255}, {40, 50, 60, 255}, {70, 80, 90, 255}, {200, 100, 0, 255}};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const int q = y / 2 * 2 + x / 2;
            if (q == 3 && x == 3) continue;
            memcpy(&img.bgra[(static_cast<size_t>(y) * 4 + x) * 4], quarter[q], 4);
        }
    IconPixels half = img;
    resizePixels(half, 4, 4);
    CHECK(half.bgra == img.bgra);
    resizePixels(half, 2, 2);
    CHECK(half.w == 2 && half.h == 2 &&
          half.bgra == Bytes{10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 50, 0, 128});
    IconPixels one;
    one.w = one.h = 1;
    one.bgra = {1, 2, 3, 4};
    resizePixels(one, 7, 5);
    bool same = one.w == 7 && one.h == 5 && one.bgra.size() == 7 * 5 * 4;
    for (size_t i = 0; same && i < one.bgra.size(); ++i)
        same = one.bgra[i] == i % 4 + 1;
    CHECK(same);

    // A wide picture in a square: its proportions stay, above and below there is nothing.
    IconPixels wide;
    wide.w = 40;
    wide.h = 20;
    wide.bgra.assign(40 * 20 * 4, 255);
    fitPixels(wide, 16);
    CHECK(wide.w == 16 && wide.h == 16 && wide.bgra.size() == 16 * 16 * 4);
    const auto alpha = [&](int x, int y) {
        return wide.bgra[(static_cast<size_t>(y) * 16 + x) * 4 + 3];
    };
    CHECK(alpha(0, 8) == 255 && alpha(15, 8) == 255 && alpha(8, 0) == 0 && alpha(8, 15) == 0 && alpha(8, 5) == 255 &&
          alpha(8, 3) == 0);
    // One whose buffer does not match what it says of itself is left alone.
    IconPixels wrong;
    wrong.w = wrong.h = 100;
    wrong.bgra.assign(12, 7);
    resizePixels(wrong, 10, 10);
    CHECK(wrong.w == 100 && wrong.bgra == Bytes(12, 7));
}

// COM is left as it was found: not started on a thread without it, and the apartment of a thread
// that has one is still there afterwards.
void testComUntouched() {
    const std::wstring installed = packageOfFamily(kCalculatorFamily),
                       package = installed.empty() ? kNoSuchPackage : installed;
    bool without = false, with = false;
    std::thread([&] {
        APTTYPE type;
        APTTYPEQUALIFIER qualifier;
        const bool before = CoGetApartmentType(&type, &qualifier) == CO_E_NOTINITIALIZED;
        PackageLogo logo;
        loadPackageLogo(package, std::wstring(), 32, logo);
        without = before && CoGetApartmentType(&type, &qualifier) == CO_E_NOTINITIALIZED;
    }).join();
    std::thread([&] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        PackageLogo logo;
        const bool loaded = loadPackageLogo(package, std::wstring(), 32, logo);
        APTTYPE type = APTTYPE_CURRENT;
        APTTYPEQUALIFIER qualifier;
        with = SUCCEEDED(hr) && SUCCEEDED(CoGetApartmentType(&type, &qualifier)) &&
               (type == APTTYPE_STA || type == APTTYPE_MAINSTA) && loaded == !installed.empty();
        if (SUCCEEDED(hr)) CoUninitialize();
    }).join();
    CHECK(without && with);
}

// ---------------------------------------------------------------- everything together
std::wstring makeWholeProgram(const TempFolder& folder, const std::wstring& name) {
    VersionSpec spec;
    spec.strings = kStrings;
    const Bytes frame = iconFrame(32, pattern32);
    return makeProgram(folder, name,
                       {{RT_VERSION, VS_VERSION_INFO, versionBlock(spec)},
                        {RT_GROUP_ICON, 1, iconDirectory({{32, frame}}, false)},
                        {RT_ICON, 1, frame}});
}

void testLongPath() {
    const TempFolder folder(L"long");
    const std::wstring program = makeWholeProgram(folder, L"short");
    std::wstring path = folder.path();
    for (int i = 0; i < 5; ++i) {
        path += L"\\" + std::wstring(48, static_cast<wchar_t>(L'a' + i)) + L" dir";
        if (!CreateDirectoryW(unlimited(path).c_str(), nullptr))
            abandon(L"cannot create a deep folder: " + errorMessage(GetLastError()));
    }
    path += L"\\long path.dat";
    writeFile(path, readFile(program));
    CHECK(path.size() > MAX_PATH + 20);
    VersionInfo v;
    CHECK(readVersionInfo(path, v) && v.fileVersion == L"1.2.3.4" && v.description == L"A file for tests");
    std::wstring near1, far1;
    CHECK(sha256File(path, far1) && sha256File(program, near1) && far1 == near1);
    CHECK(verifySignature(path).state == SignState::Unsigned);
    checkPicture(L"at the end of a long path", path, 32, pattern32);
}

// Everything the module says about one file, as one text.
std::wstring everythingAbout(const std::wstring& path) {
    VersionInfo v;
    std::wstring s = format(L"%d|", readVersionInfo(path, v)) + v.description + L"|" + v.company + L"|" +
                     v.productName + L"|" + v.fileVersion + L"|" + v.productVersion + L"|" + v.originalName + L"|" +
                     v.copyright;
    const SignatureInfo sig = verifySignature(path);
    s += L"|" + textOf(sig) + L"|" + sig.thumbprint;
    for (const int size : {16, 32}) {
        IconPixels px;
        const bool ok = loadFileIcon(path, size, px);
        s += format(L"|%d:%dx%d:", ok, px.w, px.h) + (px.bgra.empty() ? std::wstring() : sha256(px.bgra));
    }
    std::wstring hex;
    sha256File(path, hex);
    return s + L"|" + hex;
}

void testThreads() {
    const TempFolder folder(L"threads");
    const std::vector<std::wstring> files{makeWholeProgram(folder, L"ours"),
                                          exePath(),
                                          windowsProgram(true),
                                          windowsProgram(false),
                                          system32(L"kernel32.dll"),
                                          folder.file(L"missing.dat")};
    std::vector<std::wstring> alone;
    for (const auto& f : files)
        alone.push_back(everythingAbout(f));
    IconPixels icon;
    loadDefaultAppIcon(24, icon);
    std::atomic<int> compared{0}, different{0};
    std::vector<std::thread> threads;
    for (size_t t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            // Every thread goes through all files, each from another one on, so that some meet at the same file.
            for (size_t k = 0; k < files.size() * 6; ++k) {
                const size_t i = (t + k) % files.size();
                different += everythingAbout(files[i]) != alone[i];
                IconPixels px;
                different += !loadDefaultAppIcon(24, px) || px.bgra != icon.bgra;
                ++compared;
            }
        });
    for (auto& t : threads)
        t.join();
    expect(different == 0, L"four threads at once get what one gets alone",
           format(L"%d of %d answers differ", different.load(), compared.load()));
}

// A task manager asks these questions for hours: one object left behind per question would end it.
void testLeaks() {
    const TempFolder folder(L"leaks");
    const std::wstring ours = makeWholeProgram(folder, L"ours"), embedded = windowsProgram(true),
                       listed = windowsProgram(false), icon = folder.file(L"icon.ico");
    writeFile(icon, iconDirectory({{16, iconFrame(16, pattern16)}}, true));
    const auto round = [&] {
        VersionInfo v;
        IconPixels px;
        std::wstring hex;
        for (const std::wstring& f : {ours, listed, folder.file(L"missing.dat")}) {
            readVersionInfo(f, v);
            verifySignature(f);
            loadFileIcon(f, 24, px);
        }
        verifySignature(embedded);
        sha256File(ours, hex);
        loadFileIcon(icon, 32, px);
        loadDefaultAppIcon(20, px);
        PackageLogo logo;
        loadPackageLogo(kNoSuchPackage, std::wstring(), 24, logo);
    };
    for (int i = 0; i < 5; ++i)
        round();
    const auto objects = [](DWORD kind) {
        return static_cast<int>(GetGuiResources(GetCurrentProcess(), kind));
    };
    const int gdi = objects(GR_GDIOBJECTS), user = objects(GR_USEROBJECTS);
#ifdef _DEBUG
    _CrtMemState before{}, after{}, grown{};
    _CrtMemCheckpoint(&before);
#endif
    checkNoHandleLeft(L"reading everything about five files", 200, round);
#ifdef _DEBUG
    // The debug heap counts every byte. (Only in a debug build: from outside, a heap that has grown
    // cannot be told from one that has been rearranged.)
    _CrtMemCheckpoint(&after);
    _CrtMemDifference(&grown, &before, &after);
    expect(grown.lSizes[_NORMAL_BLOCK] < 200 * 64, L"... and no memory behind",
           format(L"%zd bytes more in use", static_cast<ptrdiff_t>(grown.lSizes[_NORMAL_BLOCK])));
#endif
    expect(objects(GR_GDIOBJECTS) - gdi <= 16 && objects(GR_USEROBJECTS) - user <= 16,
           L"... and no GDI or window object",
           format(L"GDI %d -> %d, USER %d -> %d", gdi, objects(GR_GDIOBJECTS), user, objects(GR_USEROBJECTS)));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"fileinfo_test",
                    {{L"version", L"version resources", testVersion},
                     {L"version-damaged", L"version resources that are wrong or lie", testDamagedVersion},
                     {L"icons", L"icons, pixel by pixel", testIcons},
                     {L"icons-windows", L"the icons of Windows itself", testWindowsIcons},
                     {L"icons-damaged", L"icon resources that are wrong or lie", testDamagedIcons},
                     {L"hash", L"SHA-256 of a file", testHash},
                     {L"signed", L"a signature inside the file, and what breaks it", testEmbeddedSignature},
                     {L"catalogue", L"a signature in a catalogue, and what breaks it", testCatalogSignature},
                     {L"unsigned", L"files without a signature, and headers that lie about it", testUnsigned},
                     {L"logos", L"logos of packaged apps", testLogos},
                     {L"resizing", L"pictures made smaller, larger and square", testResizing},
                     {L"com", L"COM is left as it was found", testComUntouched},
                     {L"long-path", L"a path longer than 260 characters", testLongPath},
                     {L"threads", L"several threads at once", testThreads},
                     {L"leaks", L"asking many times", testLeaks, nullptr, 600}});
}
