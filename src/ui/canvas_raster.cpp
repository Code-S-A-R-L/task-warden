#include "ui/canvas_raster.h"

#if !defined(_M_X64)
#error "The pixel loops use SSE2 and x64 intrinsics: this program is built for x64 only."
#endif
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <intrin.h>

namespace ui::raster {

namespace {
// Slivers of a pixel that are not worth drawing, and coverage close enough to a whole pixel: what
// float rounding makes of edges that were meant to lie on a pixel boundary.
constexpr float kSliver = 1.f / 512.f;
constexpr float kBarelyCovered = 0.002f, kFullyCovered = 0.998f;
}   // namespace

// The inner loop of nearly everything drawn. Opaque runs are a single `rep stosd`; translucent
// runs blend four pixels per step with SSE2.
void blendSpan(u32* p, int n, u32 rgb, u32 a) {
    if (n <= 0 || a == 0) return;
    if (a >= 256) {
        __stosd(reinterpret_cast<unsigned long*>(p), rgb, (size_t)n);
        return;
    }
    const __m128i zero = _mm_setzero_si128();
    const __m128i src = _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_set1_epi32((int)rgb), zero), _mm_set1_epi16((short)a));
    const __m128i inv = _mm_set1_epi16((short)(256 - a));
    while (n >= 4) {
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
        __m128i lo = _mm_unpacklo_epi8(d, zero), hi = _mm_unpackhi_epi8(d, zero);
        lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(lo, inv), src), 8);
        hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(hi, inv), src), 8);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p), _mm_packus_epi16(lo, hi));
        p += 4;
        n -= 4;
    }
    while (n-- > 0)
        blendPx(*p++, rgb, a);
}

void rect(const Target& to, float x0, float y0, float x1, float y1, u32 rgb, u32 a) {
    if (!to.px || a == 0 || !(x1 > x0) || !(y1 > y0)) return;
    const Clip& clip = to.clip;
    const int px0 = ifloor(x0 + kSliver), px1 = iceil(x1 - kSliver);   // pixel columns touched: [px0, px1)
    const int fx0 = iceil(x0 - kSliver), fx1 = ifloor(x1 + kSliver);   // fully covered columns: [fx0, fx1)
    const int py0 = std::max(ifloor(y0 + kSliver), clip.t), py1 = std::min(iceil(y1 - kSliver), clip.b);
    if (px1 <= clip.l || px0 >= clip.r) return;
    const int sl = std::max(fx0, clip.l), sr = std::min(fx1, clip.r);
    for (int y = py0; y < py1; ++y) {
        const float cy = std::min(y1, (float)(y + 1)) - std::max(y0, (float)y);
        if (cy <= kSliver) continue;
        const u32 ay = cy >= 1.f - kSliver ? a : (u32)(a * cy + 0.5f);
        u32* row = to.row(y);
        if (fx1 < fx0) {   // both edges inside one pixel column
            if (px0 >= clip.l && px0 < clip.r) blendPx(row[px0], rgb, (u32)(ay * (x1 - x0) + 0.5f));
            continue;
        }
        if (px0 < fx0 && px0 >= clip.l && px0 < clip.r) blendPx(row[px0], rgb, (u32)(ay * ((float)fx0 - x0) + 0.5f));
        if (sr > sl) blendSpan(row + sl, sr - sl, rgb, ay);
        if (px1 > fx1 && fx1 >= clip.l && fx1 < clip.r) blendPx(row[fx1], rgb, (u32)(ay * (x1 - (float)fx1) + 0.5f));
    }
}

void roundRect(const Target& to, float x0, float y0, float x1, float y1, float rad, float strokeHalf, u32 rgb, u32 a) {
    if (!to.px || a == 0 || !(x1 > x0) || !(y1 > y0)) return;
    const Clip& clip = to.clip;
    const float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
    rad = std::max(0.f, std::min(rad, std::min(hx, hy)));
    const bool filled = strokeHalf < 0;
    const float grow = filled ? 0.f : strokeHalf;
    const int px0 = ifloor(x0 - grow), px1 = iceil(x1 + grow);
    const int py0 = std::max(ifloor(y0 - grow), clip.t), py1 = std::min(iceil(y1 + grow), clip.b);
    const int edge = iceil(rad + grow * 2 + 2);   // columns next to the left/right edge that need per-pixel work
    auto coverage = [&](float px, float py) {
        const float qx = std::fabs(px - cx) - (hx - rad), qy = std::fabs(py - cy) - (hy - rad);
        const float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
        const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - rad;
        const float v = filled ? 0.5f - d : 0.5f + strokeHalf - std::fabs(d);
        return v <= 0 ? 0.f : v >= 1 ? 1.f : v;
    };
    const int l0 = std::max(px0, clip.l), l1 = std::min(std::min(px0 + edge, px1), clip.r);
    const int r0 = std::max(std::max(px1 - edge, px0 + edge), clip.l), r1 = std::min(px1, clip.r);
    for (int y = py0; y < py1; ++y) {
        const float yc = (float)y + 0.5f;
        u32* row = to.row(y);
        for (int x = l0; x < l1; ++x) {
            const float c = coverage((float)x + 0.5f, yc);
            if (c > 0) blendPx(row[x], rgb, (u32)(a * c + 0.5f));
        }
        // Between the edge columns coverage only depends on the distance to the top/bottom edge.
        const int m0 = std::max(l1, clip.l), m1 = std::min(r0, clip.r);
        if (m1 > m0) {
            const float dy = std::fabs(yc - cy) - hy;
            const float v = filled ? 0.5f - dy : 0.5f + strokeHalf - std::fabs(dy);
            if (v > 0) blendSpan(row + m0, m1 - m0, rgb, v >= 1 ? a : (u32)(a * v + 0.5f));
        }
        for (int x = std::max(r0, l1); x < r1; ++x) {
            const float c = coverage((float)x + 0.5f, yc);
            if (c > 0) blendPx(row[x], rgb, (u32)(a * c + 0.5f));
        }
    }
}

void disc(const Target& to, float cx, float cy, float radius, float strokeHalf, float startRad, float sweepRad, u32 rgb,
          u32 a) {
    if (!to.px || a == 0 || !(radius > 0)) return;
    const Clip& clip = to.clip;
    const bool filled = strokeHalf < 0;
    const float outer = filled ? radius : radius + strokeHalf;
    const float inner = filled ? -1.f : radius - strokeHalf - 1.f;
    const int px0 = std::max(ifloor(cx - outer - 1), clip.l), px1 = std::min(iceil(cx + outer + 1), clip.r);
    const int py0 = std::max(ifloor(cy - outer - 1), clip.t), py1 = std::min(iceil(cy + outer + 1), clip.b);
    const bool partial = !filled && sweepRad < kTau - 0.001f;
    const float ex0 = cx + radius * std::cos(startRad), ey0 = cy + radius * std::sin(startRad);
    const float ex1 = cx + radius * std::cos(startRad + sweepRad), ey1 = cy + radius * std::sin(startRad + sweepRad);
    const float outer2 = (outer + 1) * (outer + 1), inner2 = inner > 0 ? inner * inner : -1.f;
    for (int y = py0; y < py1; ++y) {
        const float dy = (float)y + 0.5f - cy;
        u32* row = to.row(y);
        for (int x = px0; x < px1; ++x) {
            const float dx = (float)x + 0.5f - cx;
            const float d2 = dx * dx + dy * dy;
            if (d2 > outer2 || d2 < inner2) continue;
            const float d = std::sqrt(d2);
            float c = filled ? radius + 0.5f - d : strokeHalf + 0.5f - std::fabs(d - radius);
            if (!(c > 0)) continue;
            if (partial) {
                float ang = std::atan2(dy, dx) - startRad;
                ang -= kTau * std::floor(ang / kTau);
                if (ang > sweepRad) {   // outside the sweep: only the round end caps remain
                    const float c0 = strokeHalf + 0.5f -
                                     std::sqrt((dx + cx - ex0) * (dx + cx - ex0) + (dy + cy - ey0) * (dy + cy - ey0));
                    const float c1 = strokeHalf + 0.5f -
                                     std::sqrt((dx + cx - ex1) * (dx + cx - ex1) + (dy + cy - ey1) * (dy + cy - ey1));
                    c = std::max(c0, c1);
                    if (!(c > 0)) continue;
                }
            }
            blendPx(row[x], rgb, c >= 1 ? a : (u32)(a * c + 0.5f));
        }
    }
}

// Coverage is gathered in a mask first, so that overlapping segments count once.
void Rasterizer::polyline(const Target& to, const Point* pts, int n, float halfWidth, u32 rgb, u32 a256) {
    if (!to.px || a256 == 0 || n < 1 || !(halfWidth > 0)) return;
    float minx = pts[0].x, maxx = pts[0].x, miny = pts[0].y, maxy = pts[0].y;
    for (int i = 1; i < n; ++i) {
        minx = std::min(minx, pts[i].x);
        maxx = std::max(maxx, pts[i].x);
        miny = std::min(miny, pts[i].y);
        maxy = std::max(maxy, pts[i].y);
    }
    const int bx0 = std::max(ifloor(minx - halfWidth - 1), to.clip.l),
              bx1 = std::min(iceil(maxx + halfWidth + 1), to.clip.r);
    const int by0 = std::max(ifloor(miny - halfWidth - 1), to.clip.t),
              by1 = std::min(iceil(maxy + halfWidth + 1), to.clip.b);
    if (bx1 <= bx0 || by1 <= by0) return;
    const int bw = bx1 - bx0, bh = by1 - by0;
    if (mask_.size() < (size_t)bw * bh) mask_.resize((size_t)bw * bh);   // new cells are zero, and so are the old ones
    spans_.assign((size_t)bh, Span{bw, 0});
    const float reach = halfWidth + 0.5f;
    for (int i = 0; i < std::max(1, n - 1); ++i) {
        const Point a = pts[i], b = pts[std::min(i + 1, n - 1)];
        const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
        const int sy0 = std::max(ifloor(std::min(a.y, b.y) - reach), by0),
                  sy1 = std::min(iceil(std::max(a.y, b.y) + reach), by1);
        const int sx0 = std::max(ifloor(std::min(a.x, b.x) - reach), bx0),
                  sx1 = std::min(iceil(std::max(a.x, b.x) + reach), bx1);
        // Long slanted segments: walk only the pixels near the line on each row.
        const bool narrow = len2 > 64.f * 64.f && std::fabs(dy) > 1.f;
        const float slope = narrow ? dx / dy : 0.f;
        const float ext = narrow ? (reach + 1.f) * std::sqrt(len2) / std::fabs(dy) : 0.f;
        for (int y = sy0; y < sy1; ++y) {
            const float py = (float)y + 0.5f;
            int x0 = sx0, x1 = sx1;
            if (narrow) {
                const float xc = a.x + (py - a.y) * slope;
                x0 = std::max(x0, ifloor(xc - ext));
                x1 = std::min(x1, iceil(xc + ext));
            }
            if (x1 <= x0) continue;
            Span& used = spans_[(size_t)(y - by0)];
            used.l = std::min(used.l, x0 - bx0);
            used.r = std::max(used.r, x1 - bx0);
            u8* m = mask_.data() + (size_t)(y - by0) * bw;
            for (int x = x0; x < x1; ++x) {
                const float px = (float)x + 0.5f;
                float t = len2 > 0 ? ((px - a.x) * dx + (py - a.y) * dy) / len2 : 0.f;
                t = t < 0 ? 0.f : t > 1 ? 1.f : t;
                const float ox = px - (a.x + t * dx), oy = py - (a.y + t * dy);
                const float c = reach - std::sqrt(ox * ox + oy * oy);
                if (!(c > 0)) continue;
                const u8 v = c >= 1 ? 255 : (u8)(c * 255.f + 0.5f);
                if (v > m[x - bx0]) m[x - bx0] = v;
            }
        }
    }
    for (int y = 0; y < bh; ++y) {
        const Span used = spans_[(size_t)y];
        if (used.r <= used.l) continue;
        u8* m = mask_.data() + (size_t)y * bw;
        u32* row = to.row(by0 + y) + bx0;
        for (int x = used.l; x < used.r; ++x)
            if (m[x]) blendPx(row[x], rgb, m[x] == 255 ? a256 : (a256 * m[x] + 127) / 255);
        memset(m + used.l, 0, (size_t)(used.r - used.l));
    }
}

// Exact-area anti-aliasing: each edge adds its signed coverage to an accumulation buffer, and a
// running sum along every row turns that into per-pixel coverage.
namespace {

// What an edge that crosses one row between xa and xb (cells x0i .. x1i) adds to it. `d`: how much of
// the row's height it spans, negative for an edge that goes up.
inline void accumulate(float* line, float xa, float xb, int x0i, int x1i, float d) {
    if (x1i <= x0i + 1) {
        const float xmf = 0.5f * (xa + xb) - (float)x0i;
        line[x0i] += d - d * xmf;
        line[x0i + 1] += d * xmf;
        return;
    }
    const float s = 1.f / (xb - xa);
    const float x0f = xa - (float)x0i;
    const float a0 = 0.5f * s * (1.f - x0f) * (1.f - x0f);
    const float x1f = xb - (float)x1i + 1.f;
    const float am = 0.5f * s * x1f * x1f;
    line[x0i] += d * a0;
    if (x1i == x0i + 2) {
        line[x0i + 1] += d * (1.f - a0 - am);
    } else {
        const float a1 = s * (1.5f - x0f);
        line[x0i + 1] += d * (a1 - a0);
        for (int xi = x0i + 2; xi < x1i - 1; ++xi)
            line[xi] += d * s;
        const float a2 = a1 + (float)(x1i - x0i - 3) * s;
        line[x1i - 1] += d * (1.f - a2 - am);
    }
    line[x1i] += d * am;
}

// One row from its sums. Left of `from`, the first cell an edge touched, the sum is zero; at `end`,
// after the last one, it has come back to zero - unless the shape goes on beyond the right border:
// then `end` is that border.
void fillAccumulated(u32* row, const float* line, int from, int end, u32 rgb, u32 a256) {
    float acc = 0;
    int runStart = -1;   // run of fully covered pixels, flushed as one span
    for (int x = from; x < end; ++x) {
        acc += line[x];
        const float c = std::fabs(acc);
        if (c >= kFullyCovered) {
            if (runStart < 0) runStart = x;
            continue;
        }
        if (runStart >= 0) {
            blendSpan(row + runStart, x - runStart, rgb, a256);
            runStart = -1;
        }
        if (c > kBarelyCovered) blendPx(row[x], rgb, (u32)(a256 * c + 0.5f));
    }
    if (runStart >= 0) blendSpan(row + runStart, end - runStart, rgb, a256);
}

}   // namespace

void Rasterizer::polygon(const Target& to, const Point* pts, int n, u32 rgb, u32 a256) {
    if (!to.px || a256 == 0 || n < 3) return;
    float minx = pts[0].x, maxx = pts[0].x, miny = pts[0].y, maxy = pts[0].y;
    for (int i = 1; i < n; ++i) {
        minx = std::min(minx, pts[i].x);
        maxx = std::max(maxx, pts[i].x);
        miny = std::min(miny, pts[i].y);
        maxy = std::max(maxy, pts[i].y);
    }
    const int bx0 = std::max(ifloor(minx), to.clip.l), bx1 = std::min(iceil(maxx), to.clip.r);
    const int by0 = std::max(ifloor(miny), to.clip.t), by1 = std::min(iceil(maxy), to.clip.b);
    if (bx1 <= bx0 || by1 <= by0) return;
    // an edge on the right border touches the two cells after it
    const int w = bx1 - bx0, h = by1 - by0, stride = w + 2;
    // new cells are zero, and so are the old ones
    if (accum_.size() < (size_t)stride * h) accum_.resize((size_t)stride * h);
    spans_.assign((size_t)h, Span{stride, 0});
    for (int i = 0; i < n; ++i) {
        const Point a = pts[i], b = pts[i + 1 < n ? i + 1 : 0];
        addEdge({a.x - (float)bx0, a.y - (float)by0}, {b.x - (float)bx0, b.y - (float)by0}, w, h);
    }
    for (int y = 0; y < h; ++y) {
        const Span used = spans_[(size_t)y];
        if (used.r <= used.l) continue;
        float* line = accum_.data() + (size_t)y * stride;
        fillAccumulated(to.row(by0 + y) + bx0, line, used.l, std::min(used.r, w), rgb, a256);
        memset(line + used.l, 0, (size_t)(used.r - used.l) * sizeof(float));
    }
}

// One edge of a polygon, in coordinates of the box of w x h cells.
void Rasterizer::addEdge(Point from, Point to, int w, int h) {
    if (from.y == to.y) return;
    float dir = 1.f;
    if (from.y > to.y) {
        std::swap(from, to);
        dir = -1.f;
    }
    if (to.y <= 0 || from.y >= (float)h) return;
    const float dxdy = (to.x - from.x) / (to.y - from.y), fw = (float)w;
    float x = from.x;
    if (from.y < 0) x -= from.y * dxdy;
    const int ys = std::max(0, ifloor(from.y)), ye = std::min(h, iceil(to.y));
    for (int y = ys; y < ye; ++y) {
        const float dy = std::min((float)(y + 1), to.y) - std::max((float)y, from.y);
        const float xnext = x + dxdy * dy;
        // Written so that "not a number" (the slope of an edge with next to no height can
        // overflow) ends up at the left border: these two become indices.
        float xa = std::min(x, xnext), xb = std::max(x, xnext);
        xa = xa > 0 ? (xa < fw ? xa : fw) : 0.f;
        xb = xb > 0 ? (xb < fw ? xb : fw) : 0.f;
        const int x0i = ifloor(xa), x1i = iceil(xb);
        Span& used = spans_[(size_t)y];
        used.l = std::min(used.l, x0i);
        used.r = std::max(used.r, std::max(x0i + 1, x1i) + 1);
        accumulate(accum_.data() + (size_t)y * (size_t)(w + 2), xa, xb, x0i, x1i, dy * dir);
        x = xnext;
    }
}

void picture(const Target& to, const u8* bgra, int w, int h, int x, int y, int drawnW, int drawnH, u32 a) {
    if (!to.px || !bgra || w <= 0 || h <= 0 || drawnW <= 0 || drawnH <= 0 || a == 0) return;
    const int x0 = std::max(x, to.clip.l), x1 = std::min(x + drawnW, to.clip.r);
    const int y0 = std::max(y, to.clip.t), y1 = std::min(y + drawnH, to.clip.b);
    if (x1 <= x0 || y1 <= y0) return;
    const bool exact = drawnW == w && drawnH == h;
    const float sx = (float)w / (float)drawnW, sy = (float)h / (float)drawnH;
    for (int py = y0; py < y1; ++py) {
        u32* row = to.row(py);
        for (int px = x0; px < x1; ++px) {
            u32 b, g, r, al;   // premultiplied sample
            if (exact) {
                const u8* p = bgra + ((size_t)(py - y) * w + (size_t)(px - x)) * 4;
                b = p[0];
                g = p[1];
                r = p[2];
                al = p[3];
            } else {
                const float u = ((float)(px - x) + 0.5f) * sx - 0.5f, v = ((float)(py - y) + 0.5f) * sy - 0.5f;
                const int u0 = std::clamp(ifloor(u), 0, w - 1), v0 = std::clamp(ifloor(v), 0, h - 1);
                const int u1 = std::min(u0 + 1, w - 1), v1 = std::min(v0 + 1, h - 1);
                const float fu = std::clamp(u - (float)u0, 0.f, 1.f), fv = std::clamp(v - (float)v0, 0.f, 1.f);
                const u8* p00 = bgra + ((size_t)v0 * w + u0) * 4;
                const u8* p10 = bgra + ((size_t)v0 * w + u1) * 4;
                const u8* p01 = bgra + ((size_t)v1 * w + u0) * 4;
                const u8* p11 = bgra + ((size_t)v1 * w + u1) * 4;
                auto mix = [&](int ch) {
                    const float top = (float)p00[ch] * (1 - fu) + (float)p10[ch] * fu,
                                bot = (float)p01[ch] * (1 - fu) + (float)p11[ch] * fu;
                    return (u32)(top * (1 - fv) + bot * fv + 0.5f);
                };
                b = mix(0);
                g = mix(1);
                r = mix(2);
                al = mix(3);
            }
            if (!al) continue;
            if (a < 256) {
                b = b * a >> 8;
                g = g * a >> 8;
                r = r * a >> 8;
                al = al * a >> 8;
            }
            u32& d = row[px];
            if (al >= 255) {
                d = r << 16 | g << 8 | b;
            } else {
                const u32 inv = 255 - al;
                const u32 nb = b + ((d & 0xFF) * inv + 127) / 255;
                const u32 ng = g + (((d >> 8) & 0xFF) * inv + 127) / 255;
                const u32 nr = r + (((d >> 16) & 0xFF) * inv + 127) / 255;
                d = std::min(nr, 255u) << 16 | std::min(ng, 255u) << 8 | std::min(nb, 255u);
            }
        }
    }
}

}   // namespace ui::raster
