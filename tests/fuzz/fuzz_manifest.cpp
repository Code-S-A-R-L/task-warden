// core/fileinfo_manifest: the manifest of a packaged app, the qualifiers in the names of its files, and
// the paths of its resource index. An input is a manifest file; whatever it names as a logo goes through
// the rest as well.
#include "fuzz.h"

#include "core/fileinfo_manifest.h"

using namespace fuzz;

namespace {

const std::wstring kProgram = L"C:\\Program Files\\WindowsApps\\Example_1.0.0.0_x64__0123456789abc\\App\\app.exe";

void tryName(const std::wstring& name) {
    package::LogoForm form;
    if (package::parseQualifiers(name, 44, form))
        require(form.px >= 1 && form.px <= 1024 && form.rank >= 0 && form.rank < 40,
                "a picture of an impossible size or rank");
    const std::wstring relative = package::relativeLogoPath(name);
    require(relative.find(L"..") == std::wstring::npos && (relative.empty() || relative.front() != L'\\'),
            "a logo that leads out of its folder");
    const std::wstring reference = package::indexReference(L"Example_1.0.0.0_x64__0123456789abc", relative);
    if (!reference.empty()) {
        // The one brace that ends the reference is ours, and nothing in it begins another.
        require(reference.find(L'}') == reference.size() - 1 && reference.find(L'{') == 1 &&
                    reference.rfind(L'?') == reference.find(L'?'),
                "a name that ends the reference it is put into");
    }
    const std::wstring plain = package::withoutQualifiers(name);
    require(plain.size() <= name.size() + 1, "a path that has become longer");
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using samples::bytesOf;
    const std::string whole =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
        "<!-- <Application Executable=\"no.exe\"> -->\r\n"
        "<Package xmlns=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10\" "
        "xmlns:uap=\"http://schemas.microsoft.com/appx/manifest/uap/windows10\">\r\n"
        "  <Properties>\r\n    <DisplayName>Example &amp; Co</DisplayName>\r\n    "
        "<Logo>Assets\\Store&#x4C;ogo.png</Logo>\r\n  </Properties>\r\n"
        "  <Applications>\r\n"
        "    <Application Id=\"First\" Executable=\"Other/other.exe\">\r\n"
        "      <uap:VisualElements Square44x44Logo=\"Assets\\Other.png\" BackgroundColor=\"transparent\"/>\r\n    "
        "</Application>\r\n"
        "    <Application Id=\"Second\" Executable=\"App\\app.exe\">\r\n"
        "      <uap:VisualElements DisplayName='a > b' "
        "Square150x150Logo=\"Assets\\Wide.scale-200_altform-unplated.png\" "
        "Square44x44Logo=\"Assets/Small.targetsize-32.png\" BackgroundColor=\"#336699\">\r\n"
        "        <![CDATA[ <VisualElements Logo=\"no\"/> ]]>\r\n      </uap:VisualElements>\r\n    </Application>\r\n"
        "  </Applications>\r\n</Package>\r\n";
    std::vector<Seed> out{{"whole", bytesOf(whole)}, {"utf-8-marked", bytesOf("\xEF\xBB\xBF" + whole)}};
    const std::wstring wide = widen(whole);
    Bytes little{0xFF, 0xFE}, big{0xFE, 0xFF};
    samples::putWide(little, wide, false);
    for (const wchar_t c : wide) {
        big.push_back(static_cast<u8>(c >> 8));
        big.push_back(static_cast<u8>(c));
    }
    out.push_back({"utf-16-little", little});
    out.push_back({"utf-16-big", big});
    out.push_back(
        {"windows-8", bytesOf("<Package><Applications><Application Executable=\"App\\app.exe\"><VisualElements "
                              "Logo=\"images\\logo.png\" SmallLogo=\"images\\small.png\" BackgroundColor=\"teal\"/>")});
    out.push_back({"leads-out", bytesOf("<Application><VisualElements Square44x44Logo=\"..\\..\\Windows\\x.png\" "
                                        "Logo=\"\\\\\\server\\share\\x.png\"/>")});
    out.push_back({"ends-a-reference",
                   bytesOf("<Application><VisualElements Square44x44Logo=\"a}?x@{b.png\" Logo=\"con:stream.png\"/>")});
    out.push_back({"entities",
                   bytesOf("<Properties><Logo>&#0;&#xD800;&#x110000;&#;&#x;&amp;lt;&quot;&#99999999999;&#38</Logo>")});
    out.push_back({"never-closed", bytesOf("<VisualElements Logo=\"never closed")});
    out.push_back({"comment-never-closed", bytesOf("<!-- <VisualElements Logo=\"x\"/>")});
    out.push_back(
        {"qualifiers",
         bytesOf(
             "<VisualElements "
             "Logo=\"targetsize-99999999999_scale-0_contrast-black_theme-light_lang-en-US_altform-lightunplated\"/>")});
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::wstring xml = package::decodeText(Bytes(data, data + size));
    require(xml.size() <= size, "more text than there were bytes");
    const package::Manifest m = package::readManifest(xml, kProgram);
    for (const package::LogoRef& logo : m.logos) {
        require(logo.value.size() <= xml.size(), "a value longer than the whole manifest");
        tryName(logo.value);
    }
    if (m.background) require(*m.background <= 0xFFFFFF, "a colour that is none");
    tryName(xml.substr(0, 512));
    return 0;
}
