#include "ui/canvas_fallback_icons.h"

#include <cmath>
#include <iterator>

namespace ui {

namespace {

using raster::kPi;
using raster::kTau;

// What a shape is made of. Positions and sizes are fractions of the symbol: 0,0 is its top left
// corner and 1,1 its bottom right one; angles are radians, clockwise from three o'clock.
enum class Op : u8 {
    Line,      // u,v pairs joined by a stroke of ordinary weight
    Thin,      // the same with the lighter stroke of symbols that have detail
    Area,      // u,v pairs around a filled shape
    Box,       // u0, v0, u1, v1: filled rectangle
    Frame,     // u0, v0, u1, v1: outline with softened corners
    Dot,       // u, v, radius, least radius in pixels
    Arc,       // u, v, radius, start, sweep: thin
    BoldArc,   // the same, of ordinary weight
    Gear,      // u, v, radius
};

constexpr int kMaxValues = 14;
struct Part {
    wchar_t symbol;
    Op op;
    u8 values;
    float v[kMaxValues];
};

constexpr float kLeastDot = 0.8f;   // a dot smaller than this is hardly seen

// The parts of one symbol follow each other, in the order they are drawn.
constexpr Part kParts[] = {
    {icon::ChevronRight, Op::Line, 6, {.36f, .2f, .66f, .5f, .36f, .8f}},
    {icon::ChevronDown, Op::Line, 6, {.2f, .36f, .5f, .66f, .8f, .36f}},
    {icon::ChevronUp, Op::Line, 6, {.2f, .64f, .5f, .34f, .8f, .64f}},
    {icon::Cancel, Op::Line, 4, {.22f, .22f, .78f, .78f}},
    {icon::Cancel, Op::Line, 4, {.78f, .22f, .22f, .78f}},
    {icon::Accept, Op::Line, 6, {.16f, .55f, .4f, .78f, .84f, .26f}},
    {icon::Add, Op::Line, 4, {.5f, .18f, .5f, .82f}},
    {icon::Add, Op::Line, 4, {.18f, .5f, .82f, .5f}},
    {icon::Search, Op::BoldArc, 5, {.42f, .42f, .27f, 0.f, kTau}},
    {icon::Search, Op::Line, 4, {.62f, .62f, .88f, .88f}},
    {icon::Play, Op::Area, 6, {.3f, .18f, .82f, .5f, .3f, .82f}},
    {icon::Pause, Op::Box, 4, {.24f, .18f, .42f, .82f}},
    {icon::Pause, Op::Box, 4, {.58f, .18f, .76f, .82f}},
    {icon::Stop, Op::Box, 4, {.22f, .22f, .78f, .78f}},
    {icon::Dot, Op::Dot, 4, {.5f, .5f, .3f, 0.f}},
    {icon::More, Op::Dot, 4, {.2f, .5f, .07f, 1.f}},
    {icon::More, Op::Dot, 4, {.5f, .5f, .07f, 1.f}},
    {icon::More, Op::Dot, 4, {.8f, .5f, .07f, 1.f}},
    {icon::Refresh, Op::BoldArc, 5, {.5f, .5f, .32f, -1.f, 5.f}},
    {icon::Refresh, Op::Line, 6, {.62f, .08f, .72f, .26f, .52f, .3f}},

    // ---- navigation
    {icon::Processes, Op::Box, 4, {.12f, .18f, .24f, .3f}},   // a list with markers
    {icon::Processes, Op::Thin, 4, {.38f, .24f, .88f, .24f}},
    {icon::Processes, Op::Box, 4, {.12f, .44f, .24f, .56f}},
    {icon::Processes, Op::Thin, 4, {.38f, .5f, .88f, .5f}},
    {icon::Processes, Op::Box, 4, {.12f, .7f, .24f, .82f}},
    {icon::Processes, Op::Thin, 4, {.38f, .76f, .88f, .76f}},
    // a chart line over its axis
    {icon::Performance, Op::Thin, 10, {.1f, .66f, .32f, .4f, .5f, .58f, .7f, .2f, .9f, .42f}},
    {icon::Performance, Op::Thin, 4, {.1f, .86f, .9f, .86f}},
    {icon::Network, Op::Thin, 4, {.5f, .3f, .5f, .52f}},   // three connected nodes
    {icon::Network, Op::Thin, 8, {.22f, .7f, .22f, .52f, .78f, .52f, .78f, .7f}},
    {icon::Network, Op::Dot, 4, {.5f, .2f, .1f, kLeastDot}},
    {icon::Network, Op::Dot, 4, {.22f, .8f, .1f, kLeastDot}},
    {icon::Network, Op::Dot, 4, {.78f, .8f, .1f, kLeastDot}},
    {icon::Services, Op::Gear, 3, {.5f, .5f, .44f}},
    {icon::Startup, Op::Arc, 5, {.5f, .54f, .32f, -kPi / 2 + .7f, kTau - 1.4f}},   // power symbol
    {icon::Startup, Op::Thin, 4, {.5f, .1f, .5f, .5f}},
    {icon::Clock, Op::Arc, 5, {.5f, .5f, .38f, 0.f, kTau}},
    {icon::Clock, Op::Thin, 6, {.5f, .27f, .5f, .5f, .66f, .6f}},
    {icon::Counters, Op::Frame, 4, {.08f, .16f, .92f, .84f}},   // pulse in a frame
    {icon::Counters, Op::Thin, 12, {.2f, .5f, .36f, .5f, .45f, .3f, .56f, .7f, .64f, .5f, .8f, .5f}},
    {icon::Settings, Op::Thin, 4, {.12f, .24f, .88f, .24f}},   // sliders
    {icon::Settings, Op::Thin, 4, {.12f, .5f, .88f, .5f}},
    {icon::Settings, Op::Thin, 4, {.12f, .76f, .88f, .76f}},
    {icon::Settings, Op::Dot, 4, {.34f, .24f, .1f, kLeastDot}},
    {icon::Settings, Op::Dot, 4, {.66f, .5f, .1f, kLeastDot}},
    {icon::Settings, Op::Dot, 4, {.42f, .76f, .1f, kLeastDot}},

    // ---- views
    {icon::List, Op::Thin, 4, {.14f, .24f, .86f, .24f}},
    {icon::List, Op::Thin, 4, {.14f, .5f, .86f, .5f}},
    {icon::List, Op::Thin, 4, {.14f, .76f, .86f, .76f}},
    {icon::Tree, Op::Thin, 6, {.2f, .14f, .2f, .8f, .5f, .8f}},
    {icon::Tree, Op::Thin, 4, {.2f, .46f, .5f, .46f}},
    {icon::Tree, Op::Box, 4, {.56f, .38f, .86f, .54f}},
    {icon::Tree, Op::Box, 4, {.56f, .72f, .86f, .88f}},
    {icon::Tree, Op::Box, 4, {.1f, .08f, .4f, .22f}},
    {icon::Apps, Op::Frame, 4, {.12f, .12f, .44f, .44f}},
    {icon::Apps, Op::Frame, 4, {.56f, .12f, .88f, .44f}},
    {icon::Apps, Op::Frame, 4, {.12f, .56f, .44f, .88f}},
    {icon::Apps, Op::Frame, 4, {.56f, .56f, .88f, .88f}},
    {icon::Users, Op::Arc, 5, {.5f, .3f, .17f, 0.f, kTau}},
    {icon::Users, Op::Arc, 5, {.5f, .92f, .34f, kPi, kPi}},

    // ---- devices
    {icon::Cpu, Op::Frame, 4, {.26f, .26f, .74f, .74f}},
    {icon::Cpu, Op::Thin, 4, {.4f, .08f, .4f, .24f}},
    {icon::Cpu, Op::Thin, 4, {.4f, .76f, .4f, .92f}},
    {icon::Cpu, Op::Thin, 4, {.08f, .4f, .24f, .4f}},
    {icon::Cpu, Op::Thin, 4, {.76f, .4f, .92f, .4f}},
    {icon::Cpu, Op::Thin, 4, {.6f, .08f, .6f, .24f}},
    {icon::Cpu, Op::Thin, 4, {.6f, .76f, .6f, .92f}},
    {icon::Cpu, Op::Thin, 4, {.08f, .6f, .24f, .6f}},
    {icon::Cpu, Op::Thin, 4, {.76f, .6f, .92f, .6f}},
    {icon::Memory, Op::Frame, 4, {.06f, .3f, .94f, .68f}},
    {icon::Memory, Op::Thin, 4, {.26f, .7f, .26f, .86f}},
    {icon::Memory, Op::Thin, 4, {.5f, .7f, .5f, .86f}},
    {icon::Memory, Op::Thin, 4, {.74f, .7f, .74f, .86f}},
    {icon::Disk, Op::Frame, 4, {.1f, .3f, .9f, .7f}},
    {icon::Disk, Op::Dot, 4, {.74f, .5f, .06f, kLeastDot}},
    {icon::Wifi, Op::Arc, 5, {.5f, .8f, .62f, -kPi * .75f, kPi * .5f}},
    {icon::Wifi, Op::Arc, 5, {.5f, .8f, .38f, -kPi * .75f, kPi * .5f}},
    {icon::Wifi, Op::Dot, 4, {.5f, .78f, .08f, kLeastDot}},
    {icon::Ethernet, Op::Frame, 4, {.18f, .16f, .82f, .62f}},
    {icon::Ethernet, Op::Thin, 4, {.5f, .62f, .5f, .86f}},
    {icon::Ethernet, Op::Thin, 4, {.24f, .86f, .76f, .86f}},
    {icon::Gpu, Op::Frame, 4, {.06f, .28f, .94f, .72f}},
    {icon::Gpu, Op::Arc, 5, {.34f, .5f, .12f, 0.f, kTau}},
    {icon::Gpu, Op::Thin, 4, {.6f, .42f, .8f, .42f}},
    {icon::Gpu, Op::Thin, 4, {.6f, .58f, .8f, .58f}},
    {icon::Battery, Op::Frame, 4, {.06f, .3f, .84f, .7f}},
    {icon::Battery, Op::Box, 4, {.86f, .42f, .94f, .58f}},
    {icon::Battery, Op::Box, 4, {.16f, .4f, .56f, .6f}},

    // ---- actions and states
    {icon::Delete, Op::Thin, 4, {.16f, .28f, .84f, .28f}},
    {icon::Delete, Op::Thin, 8, {.38f, .28f, .38f, .14f, .62f, .14f, .62f, .28f}},
    {icon::Delete, Op::Thin, 8, {.26f, .28f, .3f, .88f, .7f, .88f, .74f, .28f}},
    {icon::Document, Op::Thin, 12, {.22f, .1f, .58f, .1f, .78f, .3f, .78f, .9f, .22f, .9f, .22f, .1f}},
    {icon::Document, Op::Thin, 4, {.36f, .52f, .64f, .52f}},
    {icon::Document, Op::Thin, 4, {.36f, .7f, .64f, .7f}},
    {icon::Folder, Op::Thin, 14, {.1f, .24f, .4f, .24f, .5f, .36f, .9f, .36f, .9f, .8f, .1f, .8f, .1f, .24f}},
    {icon::Key, Op::Arc, 5, {.3f, .5f, .16f, 0.f, kTau}},
    {icon::Key, Op::Thin, 4, {.46f, .5f, .9f, .5f}},
    {icon::Key, Op::Thin, 4, {.74f, .5f, .74f, .68f}},
    {icon::Transfer, Op::Thin, 4, {.3f, .86f, .3f, .16f}},
    {icon::Transfer, Op::Thin, 6, {.14f, .34f, .3f, .16f, .46f, .34f}},
    {icon::Transfer, Op::Thin, 4, {.7f, .14f, .7f, .84f}},
    {icon::Transfer, Op::Thin, 6, {.54f, .66f, .7f, .84f, .86f, .66f}},
    {icon::Module, Op::Frame, 4, {.14f, .14f, .86f, .86f}},
    {icon::Module, Op::Thin, 4, {.14f, .4f, .86f, .4f}},
    {icon::Handles, Op::Arc, 5, {.36f, .5f, .2f, 0.f, kTau}},   // two links
    {icon::Handles, Op::Arc, 5, {.64f, .5f, .2f, 0.f, kTau}},
    {icon::OpenExternal, Op::Thin, 10, {.46f, .2f, .16f, .2f, .16f, .84f, .8f, .84f, .8f, .54f}},
    {icon::OpenExternal, Op::Thin, 4, {.46f, .54f, .86f, .14f}},
    {icon::OpenExternal, Op::Thin, 6, {.6f, .14f, .86f, .14f, .86f, .4f}},
    {icon::Pin, Op::Thin, 8, {.38f, .54f, .42f, .14f, .58f, .14f, .62f, .54f}},
    {icon::Pin, Op::Thin, 4, {.34f, .14f, .66f, .14f}},
    {icon::Pin, Op::Thin, 4, {.26f, .54f, .74f, .54f}},
    {icon::Pin, Op::Thin, 4, {.5f, .54f, .5f, .92f}},
    {icon::Pinned, Op::Thin, 8, {.38f, .54f, .42f, .14f, .58f, .14f, .62f, .54f}},   // the same, filled
    {icon::Pinned, Op::Thin, 4, {.34f, .14f, .66f, .14f}},
    {icon::Pinned, Op::Thin, 4, {.26f, .54f, .74f, .54f}},
    {icon::Pinned, Op::Thin, 4, {.5f, .54f, .5f, .92f}},
    {icon::Pinned, Op::Box, 4, {.42f, .16f, .58f, .54f}},
    {icon::Shield, Op::Thin, 14, {.5f, .08f, .84f, .2f, .84f, .5f, .5f, .92f, .16f, .5f, .16f, .2f, .5f, .08f}},
    {icon::Save, Op::Frame, 4, {.14f, .14f, .86f, .86f}},
    {icon::Save, Op::Thin, 8, {.34f, .14f, .34f, .38f, .66f, .38f, .66f, .14f}},
    {icon::Save, Op::Thin, 8, {.3f, .86f, .3f, .6f, .7f, .6f, .7f, .86f}},
    {icon::Info, Op::Arc, 5, {.5f, .5f, .4f, 0.f, kTau}},
    {icon::Info, Op::Thin, 4, {.5f, .46f, .5f, .72f}},
    {icon::Info, Op::Dot, 4, {.5f, .3f, .055f, kLeastDot}},
    {icon::Warning, Op::Thin, 8, {.5f, .1f, .94f, .86f, .06f, .86f, .5f, .1f}},
    {icon::Warning, Op::Thin, 4, {.5f, .38f, .5f, .62f}},
    {icon::Warning, Op::Dot, 4, {.5f, .74f, .05f, kLeastDot}},
    {icon::Error, Op::Arc, 5, {.5f, .5f, .4f, 0.f, kTau}},
    {icon::Error, Op::Thin, 4, {.36f, .36f, .64f, .64f}},
    {icon::Error, Op::Thin, 4, {.64f, .36f, .36f, .64f}},
    {icon::Target, Op::Arc, 5, {.5f, .5f, .28f, 0.f, kTau}},   // crosshair
    {icon::Target, Op::Thin, 4, {.5f, .04f, .5f, .3f}},
    {icon::Target, Op::Thin, 4, {.5f, .7f, .5f, .96f}},
    {icon::Target, Op::Thin, 4, {.04f, .5f, .3f, .5f}},
    {icon::Target, Op::Thin, 4, {.7f, .5f, .96f, .5f}},
    {icon::Leaf, Op::Thin, 14, {.16f, .84f, .22f, .42f, .5f, .18f, .86f, .12f, .82f, .5f, .58f, .76f, .16f, .84f}},
    {icon::Leaf, Op::Thin, 4, {.16f, .84f, .62f, .38f}},
    {icon::Lock, Op::Frame, 4, {.2f, .46f, .8f, .9f}},
    {icon::Lock, Op::Arc, 5, {.5f, .46f, .2f, kPi, kPi}},
};

// Symbols that share the shape of another one.
struct Alias {
    wchar_t symbol, drawnAs;
};
constexpr Alias kAliases[] = {
    {icon::Events, icon::Clock},
    {icon::Stopwatch, icon::Clock},
    {icon::WarningFilled, icon::Warning},
    {icon::ErrorBadge, icon::Error},
};

// Paths of up to kMaxValues / 2 points, placed on the screen.
struct Pen {
    raster::Rasterizer& path;
    const raster::Target& to;
    float cx, cy, size;
    u32 rgb, a256;

    float x(float u) const { return cx + (u - 0.5f) * size; }
    float y(float v) const { return cy + (v - 0.5f) * size; }
    int place(const Part& part, Point* out) const {
        const int n = part.values / 2;
        for (int i = 0; i < n; ++i)
            out[i] = {x(part.v[i * 2]), y(part.v[i * 2 + 1])};
        return n;
    }
    void draw(const Part& part) const;
    void gear(float u, float v, float radius, float halfWidth) const;
};

// A ring with eight short spokes.
void Pen::gear(float u, float v, float radius, float halfWidth) const {
    raster::disc(to, x(u), y(v), size * radius * .58f, halfWidth, 0.f, kTau, rgb, a256);
    for (int k = 0; k < 8; ++k) {
        const float angle = kTau * (float)k / 8.f, du = std::cos(angle) * radius, dv = std::sin(angle) * radius;
        const Point spoke[2] = {{x(u + du * .7f), y(v + dv * .7f)}, {x(u + du), y(v + dv)}};
        path.polyline(to, spoke, 2, halfWidth, rgb, a256);
    }
}

void Pen::draw(const Part& part) const {
    // half the width of a stroke
    const float ordinary = std::max(0.6f, size / 16.f), thin = std::max(0.55f, size / 26.f);
    const float* v = part.v;
    Point pts[kMaxValues / 2];
    switch (part.op) {
        case Op::Line: path.polyline(to, pts, place(part, pts), ordinary, rgb, a256); break;
        case Op::Thin: path.polyline(to, pts, place(part, pts), thin, rgb, a256); break;
        case Op::Area: path.polygon(to, pts, place(part, pts), rgb, a256); break;
        case Op::Box: raster::rect(to, x(v[0]), y(v[1]), x(v[2]), y(v[3]), rgb, a256); break;
        case Op::Frame: raster::roundRect(to, x(v[0]), y(v[1]), x(v[2]), y(v[3]), size * .06f, thin, rgb, a256); break;
        case Op::Dot:
            raster::disc(to, x(v[0]), y(v[1]), std::max(v[3], size * v[2]), -1.f, 0.f, kTau, rgb, a256);
            break;
        case Op::Arc: raster::disc(to, x(v[0]), y(v[1]), size * v[2], thin, v[3], v[4], rgb, a256); break;
        case Op::BoldArc: raster::disc(to, x(v[0]), y(v[1]), size * v[2], ordinary, v[3], v[4], rgb, a256); break;
        case Op::Gear: gear(v[0], v[1], v[2], thin); break;
    }
}

}   // namespace

void drawFallbackIcon(raster::Rasterizer& path, const raster::Target& to, wchar_t symbol, float cx, float cy,
                      float size, u32 rgb, u32 a256) {
    for (const Alias& a : kAliases)
        if (a.symbol == symbol) symbol = a.drawnAs;
    const Pen pen{path, to, cx, cy, size, rgb, a256};
    bool known = false;
    for (const Part& part : kParts) {
        if (part.symbol != symbol) continue;
        pen.draw(part);
        known = true;
    }
    if (!known) pen.draw(Part{symbol, Op::BoldArc, 5, {.5f, .5f, .22f, 0.f, kTau}});
}

std::wstring fallbackIconCodes() {
    std::wstring codes;
    for (const Part& part : kParts)
        if (codes.empty() || codes.back() != part.symbol) codes.push_back(part.symbol);
    for (const Alias& a : kAliases)
        codes.push_back(a.symbol);
    return codes;
}

}   // namespace ui
