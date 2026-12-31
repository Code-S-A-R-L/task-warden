// Geometry, colours and the theme of the Task Warden UI toolkit.
// All coordinates are device-independent pixels (DIPs).
#pragma once

#include <algorithm>

#include "core/common_types.h"   // (the Windows headers and the short integer names, and no more of the core)
#include "ui/canvas_icons.h"

namespace ui {

using tw::i32;
using tw::i64;
using tw::u16;
using tw::u32;
using tw::u64;
using tw::u8;

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    static constexpr Color hex(u32 rgb, float alpha = 1.f) {
        return Color{((rgb >> 16) & 0xff) / 255.f, ((rgb >> 8) & 0xff) / 255.f, (rgb & 0xff) / 255.f, alpha};
    }
    constexpr Color alpha(float na) const { return Color{r, g, b, na}; }
    constexpr Color fade(float k) const { return Color{r, g, b, a * k}; }
    // From x (t = 0) to y (t = 1).
    static constexpr Color mix(Color x, Color y, float t) {
        return Color{x.r + (y.r - x.r) * t, x.g + (y.g - x.g) * t, x.b + (y.b - x.b) * t, x.a + (y.a - x.a) * t};
    }
    // One channel as Windows and our own pixels want it, 0..255. Anything outside 0..1 (or not a
    // number) is brought into the range first: text and fills get the same colour from one Color.
    static constexpr u32 channel(float v) { return v > 0 ? (v < 1 ? (u32)(v * 255.f + 0.5f) : 255u) : 0u; }
    COLORREF colorref() const { return RGB(channel(r), channel(g), channel(b)); }
};

struct Point {
    float x = 0, y = 0;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    constexpr float r() const { return x + w; }
    constexpr float b() const { return y + h; }
    constexpr float cx() const { return x + w / 2; }
    constexpr float cy() const { return y + h / 2; }
    constexpr bool contains(Point p) const { return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h; }
    constexpr bool empty() const { return w <= 0 || h <= 0; }
    constexpr Rect inset(float d) const {
        return Rect{x + d, y + d, std::max(0.f, w - 2 * d), std::max(0.f, h - 2 * d)};
    }
    constexpr Rect inset(float dx, float dy) const {
        return Rect{x + dx, y + dy, std::max(0.f, w - 2 * dx), std::max(0.f, h - 2 * dy)};
    }
    constexpr Rect inset(float l, float t, float rr, float bb) const {
        return Rect{x + l, y + t, std::max(0.f, w - l - rr), std::max(0.f, h - t - bb)};
    }
    constexpr Rect offset(float dx, float dy) const { return Rect{x + dx, y + dy, w, h}; }
    constexpr bool intersects(const Rect& o) const { return x < o.r() && o.x < r() && y < o.b() && o.y < b(); }

    // Slicing helpers: cut a strip off this rect and return it. Never more than there is, and never
    // less than nothing: a negative amount cuts an empty strip.
    Rect takeTop(float amount) {
        amount = slice(amount, h);
        Rect s{x, y, w, amount};
        y += amount;
        h -= amount;
        return s;
    }
    Rect takeBottom(float amount) {
        amount = slice(amount, h);
        Rect s{x, y + h - amount, w, amount};
        h -= amount;
        return s;
    }
    Rect takeLeft(float amount) {
        amount = slice(amount, w);
        Rect s{x, y, amount, h};
        x += amount;
        w -= amount;
        return s;
    }
    Rect takeRight(float amount) {
        amount = slice(amount, w);
        Rect s{x + w - amount, y, amount, h};
        w -= amount;
        return s;
    }

private:
    static constexpr float slice(float amount, float extent) { return std::clamp(amount, 0.f, std::max(0.f, extent)); }
};

enum class Align : u8 { Left, Center, Right };
enum class VAlign : u8 { Top, Center, Bottom };

enum class Font : u8 {
    Body,        // 12 regular  - table cells, general text
    BodyBold,    // 12 semibold
    Small,       // 11 regular  - secondary labels, axis ticks
    SmallBold,   // 11 semibold - column headers
    Subtitle,    // 14 semibold - section titles
    Title,       // 20 semibold - page titles
    Display,     // 28 semibold - hero numbers
    Mono,        // 12 monospace
    Icon,        // 16 symbols (see canvas_icons.h)
    IconSmall,   // 12
    IconTiny,    // 9
    IconLarge,   // 20
    Count
};

// The slots of the fixed categorical palette (a colour follows the entity, never its rank).
enum class Series : u8 { Blue, Orange, Aqua, Yellow, Magenta, Green, Violet, Red };
constexpr int kSeriesCount = 8;

struct SeriesColors {
    Color slot[kSeriesCount];
    constexpr const Color& operator[](Series s) const { return slot[(int)s]; }
    constexpr Color& operator[](Series s) { return slot[(int)s]; }
    // for whoever hands the slots out in turn: 0 .. kSeriesCount - 1
    constexpr const Color& operator[](int i) const { return slot[i]; }
};

struct Theme {
    bool dark = true;
    Color plane;      // window background, navigation rail, toolbars
    Color surface;    // content panels: tables, charts
    Color raised;     // cards, inputs, table headers
    Color hover;      // hover wash
    Color pressed;    // pressed wash
    Color hairline;   // separators, chart gridlines
    Color border;     // control outlines
    Color axis;       // chart baseline
    Color text;       // primary ink
    Color text2;      // secondary ink
    Color text3;      // faint ink / disabled
    Color accent;     // interactive accent
    Color accentHover;
    Color onAccent;                           // ink on accent fills
    Color selection;                          // selected row (focused)
    Color selectionDim;                       // selected row (unfocused)
    Color good, warning, serious, critical;   // status palette (always paired with icon + label)
    SeriesColors series;                      // categorical palette, fixed order
    Color heat;                               // sequential hue for heat-mapped cells
    Color scrim;                              // modal backdrop
    Color tooltipBg, tooltipBorder;

    static Theme darkTheme();
    static Theme lightTheme();
};

}   // namespace ui
