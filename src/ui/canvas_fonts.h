// The fonts text is drawn in: which family stands for what, at which size and weight, and how the
// user wants letters smoothed.
#pragma once

#include <string>

#include "ui/base.h"

namespace ui {

enum class FontFamily : u8 { Text, Mono, Icons };

struct FontSpec {
    FontFamily family;
    float size;   // DIPs
    int weight;   // as LOGFONT counts it
    bool bold() const { return weight >= FW_SEMIBOLD; }
};
FontSpec specOf(Font f);

// The families this Windows has (first installed candidate wins). Looked for once and kept: see
// RenderContext::families.
struct FontFamilies {
    std::wstring textFamily;   // "Segoe UI Variable Text" or "Segoe UI"
    std::wstring monoFamily;
    std::wstring iconFamily;     // empty: no icon font is installed, symbols are drawn by hand
    std::wstring missingIcons;   // symbols of ours the icon font does not have (code points)
};

// Looks for them. False: GDI is out of reach just now, `out` holds the usual names; ask again later.
bool findFontFamilies(FontFamilies& out);

// The LOGFONT quality that gives the smoothing chosen in Windows' settings.
BYTE smoothingQuality();

}   // namespace ui
