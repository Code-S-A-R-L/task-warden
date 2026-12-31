// Text without Windows: the built-in bitmap font. Fixed-size cells, one per UTF-16 unit, ASCII and
// Latin-1; other characters show as a look-alike or as '?'.
#pragma once

#include <string_view>
#include <vector>

#include "ui/canvas_raster.h"

namespace ui {

struct TextCell {
    int w = 0, h = 0;   // pixels
};
// The cell of text that is `px` pixels high in GDI's reckoning (the size of a font's em square).
TextCell builtinCell(int px);

// The glyphs, at whatever cell size is asked for. There are two masters, each in regular and bold:
// the normal text size and one twice as large. A matching size is used pixel for pixel; any other
// is resampled from the master that is at least as large (so big text is never a blown-up copy of
// small text) and kept. The sizes used longest ago are forgotten when there are too many: a window
// uses about seven at one display scale, and scales come and go.
class BuiltinGlyphs {
public:
    // 8-bit coverage, cell.w x cell.h. Valid until the next call.
    const u8* glyph(int index, TextCell cell, bool bold);

private:
    struct Size {
        TextCell cell;
        bool bold = false;
        u64 lastUsed = 0;
        std::vector<u8> coverage;   // every glyph's cell, one after the other
        std::vector<u8> ready;      // per glyph: resampled yet?
    };
    std::vector<Size> sizes_;
    u64 clock_ = 0;
};

// Draws one line with its cells starting at x, y.
void drawBuiltinLine(const raster::Target& to, BuiltinGlyphs& glyphs, std::wstring_view s, int x, int y, TextCell cell,
                     bool bold, u32 rgb, u32 a256);

// Breaks text into lines of at most `cols` cells, at spaces where there are any.
void wrapBuiltinText(std::wstring_view s, int cols, std::vector<std::wstring_view>& lines);

}   // namespace ui
