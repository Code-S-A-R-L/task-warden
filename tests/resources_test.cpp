// Tests for the parts of core/fileinfo that work on bytes: the manifest of a packaged app, the pictures in
// an icon resource, the version resource. Everything is made up in memory. (What comes of whole files is
// in fileinfo_test; tests/fuzz hands the same functions whatever it can think of.)
#include "harness.h"
#include "samples.h"

#include "core/fileinfo_iconres.h"
#include "core/fileinfo_manifest.h"
#include "core/fileinfo_version.h"
#include "core/png.h"

using namespace tests;
using namespace samples;

namespace {

// ---------------------------------------------------------------- manifests
const std::wstring kProgram = L"C:\\Program Files\\WindowsApps\\Example\\App\\app.exe";

// The first logo with a value, and what it is drawn for.
std::wstring firstLogo(const package::Manifest& m) {
    for (const package::LogoRef& logo : m.logos)
        if (!logo.value.empty()) return logo.value + format(L" %d", logo.nominalPx);
    return L"(none)";
}
std::wstring logoOf(const std::wstring& xml, const std::wstring& program = kProgram) {
    return firstLogo(package::readManifest(xml, program));
}

void testManifest() {
    const std::wstring two = L"<?xml version='1.0'?><!DOCTYPE x><Package "
                             L"xmlns:uap='u'><Properties><Logo>Assets\\Store.png</Logo></Properties><Applications>"
                             L"<Application Id='A' Executable='Other/other.exe'><uap:VisualElements "
                             L"Square44x44Logo='other.png' BackgroundColor='#102030'/></Application>"
                             L"<Application Id='B' Executable='App\\app.exe'><uap:VisualElements DisplayName='a > b' "
                             L"Square150x150Logo='wide.png' Square44x44Logo=\" small.png \" "
                             L"BackgroundColor='Teal'></uap:VisualElements></Application>"
                             L"</Applications></Package>";
    const package::Manifest ours = package::readManifest(two, kProgram);
    CHECK(firstLogo(ours) == L"small.png 44" && ours.background == 0x008080u);
    // A path is given with either kind of slash. For a program that is none of them the first one is taken.
    CHECK(logoOf(two, L"D:\\x\\Other\\other.exe") == L"other.png 44" &&
          package::readManifest(two, L"D:\\x\\nobody.exe").background == 0x102030u);
    CHECK(logoOf(two, L"D:\\x\\myapp.exe") == L"other.png 44");   // (the end of a longer name is not the name)
    // Older manifests, and one that has nothing but the logo for the store.
    CHECK(logoOf(L"<Application><VisualElements Logo='l.png' SmallLogo='s.png'/></Application>") == L"s.png 30");
    CHECK(logoOf(L"<Properties><Logo> store.png </Logo></Properties><Application/>") == L"store.png 50");
    CHECK(logoOf(L"<Logo>not in its place</Logo>") == L"(none)" && logoOf(L"") == L"(none)" &&
          logoOf(L"<Properties/><Logo>x</Logo>") == L"(none)");

    // What looks like a tag in a comment, a CDATA section or a quoted value is none.
    CHECK(logoOf(L"<!-- <VisualElements Logo='no'/> --><![CDATA[<VisualElements Logo='no'/>]]><VisualElements "
                 L"Text='<VisualElements Logo=\"no\"/>' Logo='yes'/>") == L"yes 150");
    CHECK(logoOf(L"<!-- <VisualElements Logo='no'/>") == L"(none)" &&
          logoOf(L"<VisualElements Logo='no") == L"(none)" && logoOf(L"<VisualElements Logo=no/>") == L"(none)");
    // References to characters.
    CHECK(logoOf(L"<VisualElements Logo='a&amp;b&#x20AC;&#65;&lt;&#x1F600;'/>") == L"a&b\u20ACA<\xD83D\xDE00 150");
    // what is none stays as it is
    CHECK(logoOf(L"<VisualElements Logo='&#0;&#xD800;&#x110000;&#;&bad;&'/>") ==
          L"&#0;&#xD800;&#x110000;&#;&bad;& 150");

    const auto color = [](const wchar_t* name) {
        return package::readManifest(std::wstring(L"<VisualElements BackgroundColor='") + name + L"'/>", L"")
            .background;
    };
    CHECK(color(L"#FF8000") == 0xFF8000u && color(L"black") == 0u && color(L"ORANGE") == 0xFFA500u);
    CHECK(!color(L"transparent") && !color(L"#12345") && !color(L"#1234567") && !color(L"#-12345") &&
          !color(L"# 12345") && !color(L"#12345g") && !color(L""));
}

void testManifestText() {
    const auto decoded = [](std::initializer_list<int> bytes) {
        Bytes b;
        for (const int v : bytes)
            b.push_back(static_cast<u8>(v));
        return package::decodeText(b);
    };
    CHECK(decoded({'a', 0xC3, 0xA9}) == L"a\u00E9" && decoded({0xEF, 0xBB, 0xBF, 'a'}) == L"a");
    CHECK(decoded({0xFF, 0xFE, 'a', 0, 0xAC, 0x20}) == L"a\u20AC" &&
          decoded({0xFE, 0xFF, 0, 'a', 0x20, 0xAC}) == L"a\u20AC");
    CHECK(decoded({0xFF, 0xFE, 'a', 0, 'b'}) == L"a" && decoded({0xFF, 0xFE}).empty() && decoded({}).empty() &&
          decoded({0xFF}).size() == 1);
}

void testLogoNames() {
    const auto form = [](const wchar_t* qualifiers) {
        package::LogoForm f;
        return package::parseQualifiers(qualifiers, 44, f) ? format(L"%d/%d", f.px, f.rank) : std::wstring(L"(no)");
    };
    CHECK(form(L"") == L"44/32" && form(L"scale-200") == L"88/24" && form(L"targetsize-32") == L"32/16");
    CHECK(form(L"targetsize-32_altform-unplated") == L"32/0" &&
          form(L"ALTFORM-lightunplated_TargetSize-16") == L"16/8" && form(L"lang-en_scale-100") == L"44/25");
    CHECK(form(L"contrast-black") == L"(no)" && form(L"contrast-standard") == L"44/32" && form(L"scale-0") == L"(no)" &&
          form(L"scale-x") == L"(no)" && form(L"scale") == L"(no)");
    CHECK(form(L"targetsize-1024") == L"1024/16" && form(L"targetsize-1025") == L"(no)" &&
          form(L"targetsize-99999999999999") == L"(no)" && form(L"scale-1") == L"1/24");
    CHECK(form(L"a_b_c_d_e_f_g_h_i_j_k") == L"44/39");   // however many there are, the kind of picture counts more

    CHECK(package::relativeLogoPath(L"Assets/a.png") == L"Assets\\a.png" &&
          package::relativeLogoPath(L"\\\\server\\a.png") == L"server\\a.png");
    CHECK(package::relativeLogoPath(L"..\\a.png").empty() && package::relativeLogoPath(L"a/../../b.png").empty() &&
          package::relativeLogoPath(L"//").empty() && package::relativeLogoPath(L"").empty());
    const std::wstring name = L"Example_1.0.0.0_x64__abc";
    CHECK(package::indexReference(name, L"Assets\\a.png") ==
          L"@{Example_1.0.0.0_x64__abc?ms-resource:///Files/Assets/a.png}");
    for (const wchar_t* odd : {L"a}b", L"a{b", L"a?b", L"@a", L"a:b", L"a*", L"\"a", L"<a", L"a>", L"a|b", L""})
        expect(package::indexReference(name, odd).empty(), std::wstring(L"not put into a reference: ") + odd);
    CHECK(package::indexReference(L"", L"a.png").empty() && package::indexReference(L"a}b", L"a.png").empty());
    CHECK(package::withoutQualifiers(L"C:\\p\\en-US\\a.scale-200_x.png") == L"C:\\p\\en-US\\a.png" &&
          package::withoutQualifiers(L"C:\\p\\a.png") == L"C:\\p\\a.png");
    CHECK(package::withoutQualifiers(L"a.png").empty() && package::withoutQualifiers(L"C:\\p\\a").empty() &&
          package::withoutQualifiers(L"C:\\p\\.png").empty() && package::withoutQualifiers(L"").empty());
}

// ---------------------------------------------------------------- icons
Bytes groupOf(std::initializer_list<std::array<int, 3>> frames) {   // edge, bits per pixel, id
    Bytes b;
    put16(b, 0);
    put16(b, 1);
    put16(b, static_cast<u32>(frames.size()));
    for (const auto& [edge, depth, id] : frames) {
        for (const int v : {edge, edge, 0, 0})
            b.push_back(static_cast<u8>(v));
        put16(b, 1);
        put16(b, static_cast<u32>(depth));
        put32(b, 100);
        put16(b, static_cast<u32>(id));
    }
    return b;
}

void testIconGroups() {
    // (0 stands for 256)
    const Bytes group = groupOf({{16, 8, 1}, {16, 32, 2}, {32, 32, 3}, {0, 32, 4}, {48, 32, 5}});
    const auto order = [&](int wanted) {
        std::wstring ids;
        for (const iconres::Frame& f : iconres::framesOf(group, wanted))
            ids += std::to_wstring(f.id);
        return ids;
    };
    expect(order(16) == L"21354", L"the size that was drawn, the one with more colours first; then the larger ones",
           order(16));
    expect(order(20) == L"35421", L"a size nobody drew: the next larger one", order(20));
    expect(order(64) == L"45321" && order(300) == L"45321", L"the smaller ones come last, the largest of them first",
           order(64) + L", " + order(300));
    CHECK(iconres::framesOf(group, 16).back().width == 256);

    Bytes odd = group;
    odd[4] = odd[5] = 0xFF;
    CHECK(iconres::framesOf(odd, 16).size() == 5);   // no more than there is room for
    odd[2] = 2;
    CHECK(iconres::framesOf(odd, 16).empty());   // a cursor
    for (size_t n = 0; n < group.size(); ++n) {
        const size_t frames =
            iconres::framesOf(Bytes(group.begin(), group.begin() + static_cast<ptrdiff_t>(n)), 16).size();
        if (frames != (n < 6 ? 0 : (n - 6) / 14))
            expect(false, format(L"a list of %zu bytes", n), format(L"%zu pictures", frames));
    }
}

void testIconPictures() {
    using iconres::Kind;
    const Bytes good =
        iconFrame(16, [](int x, int y) { return Pixel{static_cast<u8>(x), static_cast<u8>(y), 9, 255}; });
    const auto kindOf = [](Bytes b) {
        return iconres::examine(b);
    };
    Bytes same = good;
    // (its header says nothing but what is written anew)
    CHECK(iconres::examine(same) == Kind::Bitmap && same == good);
    for (const u16 depth : {u16(1), u16(4), u16(8)})
        expect(kindOf(paletteFrame(16, depth)) == Kind::Bitmap, format(L"a picture with a palette, %u bits", depth));
    CHECK(kindOf(Bytes(kSignature, kSignature + 8)) == Kind::Png &&
          kindOf(Bytes(kSignature, kSignature + 7)) == Kind::Bad && kindOf({}) == Kind::Bad);

    // One that lies about a field of its header, or is shorter than that says.
    const auto with = [&](size_t offset, u32 value, size_t bytes) {
        Bytes b = good;
        memcpy(&b[offset], &value, bytes);
        return b;
    };
    using Header = BITMAPINFOHEADER;
    for (const u32 v : {0u, 12u, 39u, 41u, 124u, 0xFFFFFFFFu})
        expect(kindOf(with(offsetof(Header, biSize), v, 4)) == Kind::Bad,
               format(L"a header of %u bytes is refused", v));
    for (const u32 v : {0u, 18u, 1025u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFF0u})
        expect(kindOf(with(offsetof(Header, biWidth), v, 4)) == Kind::Bad,
               format(L"a width of %d is refused", static_cast<int>(v)));
    for (const u32 v : {0u, 1u, 31u, 36u, 2050u, 0x7FFFFFFEu, 0xFFFFFFE0u})
        expect(kindOf(with(offsetof(Header, biHeight), v, 4)) == Kind::Bad,
               format(L"a height of %d is refused", static_cast<int>(v)));
    for (const u32 v : {0u, 2u, 3u, 5u, 31u, 33u, 64u, 0xFFFFu})
        expect(kindOf(with(offsetof(Header, biBitCount), v, 2)) == Kind::Bad,
               format(L"%u bits a pixel are refused", v));
    for (const u32 v : {1u, 2u, 3u, 4u, 5u})
        expect(kindOf(with(offsetof(Header, biCompression), v, 4)) == Kind::Bad,
               format(L"compression %u is refused", v));
    CHECK(kindOf(with(offsetof(Header, biPlanes), 2, 2)) == Kind::Bad &&
          kindOf(with(offsetof(Header, biClrUsed), 257, 4)) == Kind::Bad &&
          kindOf(with(offsetof(Header, biClrUsed), 0xFFFFFFFF, 4)) == Kind::Bad);
    Bytes palette = paletteFrame(16, 4);
    const u32 colors = 17;
    memcpy(&palette[offsetof(Header, biClrUsed)], &colors, 4);
    CHECK(kindOf(palette) == Kind::Bad);

    const size_t mask = 16 * 4;   // bytes at the end: what is transparent
    for (size_t n = 0; n < good.size(); ++n) {
        Bytes cut(good.begin(), good.begin() + static_cast<ptrdiff_t>(n));
        const Kind kind = iconres::examine(cut);
        // (The picture itself has to be whole. A mask that is not is filled up: with 32 bits a pixel it hides nothing.)
        const bool right =
            n < good.size() - mask ? kind == Kind::Bad : kind == Kind::Bitmap && cut.size() == good.size();
        if (!right)
            expect(false, format(L"a picture cut after %zu of %zu bytes", n, good.size()),
                   format(L"kind %d, %zu bytes", static_cast<int>(kind), cut.size()));
    }
    Bytes cut = paletteFrame(16, 8);
    cut.pop_back();
    CHECK(kindOf(cut) == Kind::Bad);
    // Fields that nobody needs do not reach Windows, and nor does what follows the picture.
    Bytes noisy = with(offsetof(Header, biSizeImage), 0xFFFFFFFF, 4);
    const u32 junk[4] = {0x11111111, 0x22222222, 0, 0x33333333};
    memcpy(&noisy[offsetof(Header, biXPelsPerMeter)], junk, sizeof(junk));
    noisy.resize(noisy.size() + 1000, 0xEE);
    CHECK(iconres::examine(noisy) == Kind::Bitmap && noisy == good);
}

// ---------------------------------------------------------------- version resources
void testVersionBlocks() {
    if (!haveDll(L"version.dll")) return skip(L"version resources", L"this Windows has no version library");
    VersionSpec spec;
    spec.strings = kStrings;
    const Bytes good = versionBlock(spec);
    Bytes block = good;
    // one that is right stays as it is
    CHECK(version::repairBlock(block) && std::equal(good.begin(), good.end(), block.begin()) &&
          block.size() > good.size());
    VersionInfo v;
    block = good;
    CHECK(version::readBlock(block, v) && v.company == L"Example S\u00E0rl" && v.fileVersion == L"1.2.3.4" &&
          v.productVersion == L"5.6.7.8" && v.originalName == L"example.exe");

    // Not a version block at all.
    for (const Bytes& none : {Bytes(), Bytes(5, 0), Bytes(200, 0), Bytes(200, 0xFF),
                              bytesOf("this is a text and nothing else, but long enough to be one")}) {
        Bytes b = none;
        expect(!version::repairBlock(b), format(L"%zu bytes that are none are refused", none.size()));
    }
    Bytes renamed = good;
    renamed[6] = 'v';
    CHECK(!version::repairBlock(renamed));

    // A text that says it goes on to the end of the world: what follows it is lost, what comes before is not.
    const auto at = [&](const wchar_t* key) {
        const auto* p = reinterpret_cast<const u8*>(key);
        return static_cast<size_t>(std::search(good.begin(), good.end(), p, p + wcslen(key) * 2) - good.begin()) - 6;
    };
    block = good;
    block[at(L"LegalCopyright")] = block[at(L"LegalCopyright") + 1] = 0xFF;
    CHECK(version::readBlock(block, v) && v.company == L"Example S\u00E0rl" && v.description == L"A file for tests" &&
          v.originalName.empty() && v.productName.empty());
    // One that says it is empty: the same.
    block = good;
    block[at(L"OriginalFilename")] = block[at(L"OriginalFilename") + 1] = 0;
    CHECK(version::readBlock(block, v) && v.copyright == L"\u00A9 nobody" && v.originalName.empty() &&
          v.productName.empty());
    // The value alone says it is longer than its block.
    block = good;
    block[at(L"CompanyName") + 2] = block[at(L"CompanyName") + 3] = 0xFF;
    CHECK(version::readBlock(block, v) && v.company == L"Example S\u00E0rl" && v.description == L"A file for tests");
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"resources_test",
                    {{L"manifest", L"what a package says about its applications", testManifest},
                     {L"manifest-text", L"the encodings a manifest comes in", testManifestText},
                     {L"logo-names", L"the names of picture files, and the resource index", testLogoNames},
                     {L"icon-groups", L"which picture of an icon is taken", testIconGroups},
                     {L"icon-pictures", L"what is let through to Windows' icon decoder", testIconPictures},
                     {L"version", L"version resources, whole and damaged", testVersionBlocks}});
}
