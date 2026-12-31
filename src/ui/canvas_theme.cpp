// The colours the program is drawn in.
#include "ui/base.h"

namespace ui {

Theme Theme::darkTheme() {
    Theme t;
    t.dark = true;
    t.plane = Color::hex(0x101010);
    t.surface = Color::hex(0x191919);
    t.raised = Color::hex(0x212121);
    t.hover = Color::hex(0xffffff, 0.055f);
    t.pressed = Color::hex(0xffffff, 0.035f);
    t.hairline = Color::hex(0x2c2c2c);
    t.border = Color::hex(0x3a3a3a);
    t.axis = Color::hex(0x474747);
    t.text = Color::hex(0xefefef);
    t.text2 = Color::hex(0x9c9c9c);
    t.text3 = Color::hex(0x6b6b6b);
    t.accent = Color::hex(0x338ced);
    t.accentHover = Color::hex(0x519ced);
    t.onAccent = Color::hex(0xffffff);
    t.selection = Color::hex(0x338ced, 0.30f);
    t.selectionDim = Color::hex(0xffffff, 0.09f);
    t.good = Color::hex(0x0aac23);
    t.warning = Color::hex(0xfbb315);
    t.serious = Color::hex(0xf18a59);
    t.critical = Color::hex(0xdc3c3d);
    t.series[Series::Blue] = Color::hex(0x338ced);
    t.series[Series::Orange] = Color::hex(0xe76624);
    t.series[Series::Aqua] = Color::hex(0x00a888);
    t.series[Series::Yellow] = Color::hex(0xd28e05);
    t.series[Series::Magenta] = Color::hex(0xe24d8b);
    t.series[Series::Green] = Color::hex(0x0aac23);
    t.series[Series::Violet] = Color::hex(0x9887ef);
    t.series[Series::Red] = Color::hex(0xeb6263);
    t.heat = Color::hex(0x338ced);
    t.scrim = Color::hex(0x000000, 0.55f);
    t.tooltipBg = Color::hex(0x2b2b2b);
    t.tooltipBorder = Color::hex(0x484848);
    return t;
}

Theme Theme::lightTheme() {
    Theme t;
    t.dark = false;
    t.plane = Color::hex(0xf3f3f3);
    t.surface = Color::hex(0xffffff);
    t.raised = Color::hex(0xf7f7f7);
    t.hover = Color::hex(0x000000, 0.045f);
    t.pressed = Color::hex(0x000000, 0.075f);
    t.hairline = Color::hex(0xe7e7e7);
    t.border = Color::hex(0xd0d0d0);
    t.axis = Color::hex(0xc2c2c2);
    t.text = Color::hex(0x191919);
    t.text2 = Color::hex(0x666666);
    t.text3 = Color::hex(0x999999);
    t.accent = Color::hex(0x257de0);
    t.accentHover = Color::hex(0x1b64be);
    t.onAccent = Color::hex(0xffffff);
    t.selection = Color::hex(0x257de0, 0.20f);
    t.selectionDim = Color::hex(0x000000, 0.07f);
    t.good = Color::hex(0x0aac23);
    t.warning = Color::hex(0xfbb315);
    t.serious = Color::hex(0xf18a59);
    t.critical = Color::hex(0xdc3c3d);
    t.series[Series::Blue] = Color::hex(0x257de0);
    t.series[Series::Orange] = Color::hex(0xf47230);
    t.series[Series::Aqua] = Color::hex(0x00b894);
    t.series[Series::Yellow] = Color::hex(0xf2a600);
    t.series[Series::Magenta] = Color::hex(0xee7fac);
    t.series[Series::Green] = Color::hex(0x008a17);
    t.series[Series::Violet] = Color::hex(0x6a4ce2);
    t.series[Series::Red] = Color::hex(0xec4647);
    t.heat = Color::hex(0x257de0);
    t.scrim = Color::hex(0x000000, 0.32f);
    t.tooltipBg = Color::hex(0xffffff);
    t.tooltipBorder = Color::hex(0xcfcfcf);
    return t;
}

}   // namespace ui
