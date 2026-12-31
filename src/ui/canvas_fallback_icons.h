// The symbols of canvas_icons.h drawn by hand: in safe graphics, when Windows has no icon font, and
// for a symbol the installed icon font lacks.
#pragma once

#include <string>

#include "ui/canvas_raster.h"

namespace ui {

// Draws the symbol centred on cx, cy, `size` pixels across. One without a shape of its own becomes a
// small neutral ring.
void drawFallbackIcon(raster::Rasterizer& pen, const raster::Target& to, wchar_t symbol, float cx, float cy, float size,
                      u32 rgb, u32 a256);

// Every symbol that has a shape here, each once.
std::wstring fallbackIconCodes();

}   // namespace ui
