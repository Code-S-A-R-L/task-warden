// Which parts of Windows the toolkit may build on at this moment, one answer for each. "Safe graphics" is
// a way of drawing; what follows from it for text boxes, menus and scrolling is decided in one place:
// RenderContext::capabilities (ui/canvas_context.h).
#pragma once

#include "ui/base.h"

namespace ui {

enum class Facility : u32 { Gdi = 1, Edit = 2, Menu = 4, Window = 8 };

struct Capabilities {
    bool gdiText = true;       // letters drawn by GDI rather than with the built-in font
    bool nativeEdits = true;   // text boxes on top of an EDIT control rather than drawn by us
    bool nativeMenus = true;
    bool smoothScroll = true;   // the drawing mode allows it (the user's choice and the machine's load come on top)
};

}   // namespace ui
