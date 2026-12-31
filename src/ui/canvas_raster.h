// Shapes drawn into a plain 32-bit pixel buffer (0x00RRGGBB), with anti-aliased edges. Everything
// the program shows apart from letters is made of these. Pure computing: no Windows call, no state
// but the scratch memory of Rasterizer.
//
// Coordinates are physical pixels, as floats, and may be anything a layout or a sample can turn
// into: huge, infinite, not a number. Every function turns them into whole pixels through the
// saturating conversions below and stays inside the clip rectangle, which must lie in the buffer.
#pragma once

#include <vector>

#include "ui/base.h"

namespace ui::raster {

constexpr float kPi = 3.14159265f, kTau = 6.28318531f;

// Further from the origin than any pixel, and still exact as a float and far from the limits of an
// int, so that sums of two such numbers stay harmless.
constexpr float kFar = 16777216.f;   // 2^24

// Float to whole pixel. Out of range means the end of the range; "not a number" the lower end.
inline int ifloor(float v) {
    if (!(v > -kFar)) return -(int)kFar;
    if (v >= kFar) return (int)kFar;
    const int i = (int)v;
    return i - (v < (float)i);
}
inline int iceil(float v) {
    if (!(v > -kFar)) return -(int)kFar;
    if (v >= kFar) return (int)kFar;
    const int i = (int)v;
    return i + (v > (float)i);
}
inline int iround(float v) {
    return ifloor(v + 0.5f);
}

inline u32 toRgb(Color c) {
    return Color::channel(c.r) << 16 | Color::channel(c.g) << 8 | Color::channel(c.b);
}
// Opacity in 256ths, 0..256.
inline u32 toA256(float a) {
    return a > 0 ? (a < 1 ? (u32)(a * 256.f + 0.5f) : 256u) : 0u;
}

struct Clip {
    int l = 0, t = 0, r = 0, b = 0;
    bool empty() const { return r <= l || b <= t; }
    Clip within(const Clip& o) const {   // the part of this one that lies in `o`; empty, never inside out
        Clip c{std::max(l, o.l), std::max(t, o.t), std::min(r, o.r), std::min(b, o.b)};
        c.r = std::max(c.r, c.l);
        c.b = std::max(c.b, c.t);
        return c;
    }
};

// Where to draw: a buffer, and the part of it that may be touched.
struct Target {
    u32* px = nullptr;
    int stride = 0;   // pixels per row
    Clip clip;
    u32* row(int y) const { return px + (size_t)y * (size_t)stride; }
};

// d = d + (rgb - d) * a / 256, a in 0..256.
inline void blendPx(u32& d, u32 rgb, u32 a) {
    const u32 inv = 256 - a;
    const u32 rb = (((rgb & 0xFF00FF) * a + (d & 0xFF00FF) * inv) >> 8) & 0xFF00FF;
    const u32 g = (((rgb & 0x00FF00) * a + (d & 0x00FF00) * inv) >> 8) & 0x00FF00;
    d = rb | g;
}
// A run of n pixels with one colour and one opacity.
void blendSpan(u32* p, int n, u32 rgb, u32 a);

// `a` is the opacity in 256ths everywhere. An axis-aligned rectangle; fractional edges give partly
// covered border pixels.
void rect(const Target& to, float x0, float y0, float x1, float y1, u32 rgb, u32 a);
// Rounded rectangle. strokeHalf < 0: filled. Otherwise an outline of half-width strokeHalf centred
// on the edge of [x0,x1] x [y0,y1], whose corners have radius `rad`.
void roundRect(const Target& to, float x0, float y0, float x1, float y1, float rad, float strokeHalf, u32 rgb, u32 a);
// Disc (strokeHalf < 0), or ring, or arc (sweepRad < 2 pi) with round ends.
void disc(const Target& to, float cx, float cy, float radius, float strokeHalf, float startRad, float sweepRad, u32 rgb,
          u32 a);
// A picture (premultiplied BGRA) stretched over the rectangle at x, y.
void picture(const Target& to, const u8* bgra, int w, int h, int x, int y, int drawnW, int drawnH, u32 a);

// Paths need scratch memory, which is kept from one to the next: drawing a graph allocates nothing.
class Rasterizer {
public:
    // Open path with round joins and ends. Overlapping segments of a translucent line are not
    // blended twice.
    void polyline(const Target& to, const Point* pts, int n, float halfWidth, u32 rgb, u32 a);
    // Filled, closed.
    void polygon(const Target& to, const Point* pts, int n, u32 rgb, u32 a);

private:
    struct Span {
        int l, r;
    };
    void addEdge(Point from, Point to, int w, int h);

    // Both are all zero between calls: a path clears the cells it used, not the whole box around it.
    std::vector<u8> mask_;
    std::vector<float> accum_;
    std::vector<Span> spans_;   // per row: the cells used
};

}   // namespace ui::raster
