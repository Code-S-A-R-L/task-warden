#include "ui/canvas_fonts.h"

#include <vector>

#include "ui/canvas_fallback_icons.h"
#include "ui/canvas_gdi.h"

namespace ui {

FontSpec specOf(Font f) {
    switch (f) {
        case Font::BodyBold: return {FontFamily::Text, 12.f, FW_SEMIBOLD};
        case Font::Small: return {FontFamily::Text, 11.f, FW_NORMAL};
        case Font::SmallBold: return {FontFamily::Text, 11.f, FW_SEMIBOLD};
        case Font::Subtitle: return {FontFamily::Text, 14.f, FW_SEMIBOLD};
        case Font::Title: return {FontFamily::Text, 20.f, FW_SEMIBOLD};
        case Font::Display: return {FontFamily::Text, 28.f, FW_SEMIBOLD};
        case Font::Mono: return {FontFamily::Mono, 12.f, FW_NORMAL};
        case Font::Icon: return {FontFamily::Icons, 16.f, FW_NORMAL};
        case Font::IconSmall: return {FontFamily::Icons, 12.f, FW_NORMAL};
        case Font::IconTiny: return {FontFamily::Icons, 9.f, FW_NORMAL};
        case Font::IconLarge: return {FontFamily::Icons, 20.f, FW_NORMAL};
        default: return {FontFamily::Text, 12.f, FW_NORMAL};
    }
}

namespace {

bool familyExists(HDC dc, const wchar_t* name) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, name, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        dc, &lf,
        [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
            *reinterpret_cast<bool*>(lp) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    return found;
}

// Which of our symbols does this icon font not have? (The one of Windows 10 lacks some that
// Windows 11 has, and a damaged one can lack any.) Asked once for all of them. When it cannot be
// found out, none: they are then drawn with whatever the font has.
std::wstring missingFrom(HDC dc, const std::wstring& family) {
    LOGFONTW lf{};
    lf.lfHeight = -16;
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, family.c_str(), _TRUNCATE);
    const GdiObject<HFONT> font(CreateFontIndirectW(&lf));
    const HGDIOBJ before = font ? SelectObject(dc, font.get()) : nullptr;
    if (!before) return {};
    const std::wstring codes = fallbackIconCodes();
    std::vector<WORD> glyphs(codes.size(), 0);
    const bool known =
        GetGlyphIndicesW(dc, codes.c_str(), (int)codes.size(), glyphs.data(), GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR;
    SelectObject(dc, before);
    std::wstring missing;
    for (size_t i = 0; known && i < codes.size(); ++i)
        if (glyphs[i] == 0xFFFF) missing.push_back(codes[i]);
    return missing;
}

}   // namespace

bool findFontFamilies(FontFamilies& out) {
    FontFamilies f;
    f.textFamily = L"Segoe UI";
    f.monoFamily = L"Consolas";
    f.iconFamily = L"Segoe MDL2 Assets";
    const MemoryDc dc(CreateCompatibleDC(nullptr));
    if (dc) {
        for (const wchar_t* name : {L"Segoe UI Variable Text", L"Segoe UI"})
            if (familyExists(dc.get(), name)) {
                f.textFamily = name;
                break;
            }
        for (const wchar_t* name : {L"Cascadia Mono", L"Consolas", L"Courier New"})
            if (familyExists(dc.get(), name)) {
                f.monoFamily = name;
                break;
            }
        // Asking for a font that is not there gives some other font, which has none of the symbols
        // and shows boxes: without an icon font its name stays empty.
        f.iconFamily.clear();
        for (const wchar_t* name : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"})
            if (familyExists(dc.get(), name)) {
                f.iconFamily = name;
                break;
            }
        if (!f.iconFamily.empty()) f.missingIcons = missingFrom(dc.get(), f.iconFamily);
    }
    out = std::move(f);
    return dc != nullptr;
}

BYTE smoothingQuality() {
    BOOL smooth = FALSE;
    UINT type = 0;
    if (SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0, &smooth, 0) && smooth &&
        SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0) && type == FE_FONTSMOOTHINGCLEARTYPE)
        return CLEARTYPE_QUALITY;
    return DEFAULT_QUALITY;   // greyscale, or none: as Windows does it everywhere else
}

}   // namespace ui
