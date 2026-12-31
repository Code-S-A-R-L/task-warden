#include "ui/graph.h"

#include <cmath>

#include "ui/graph_words.h"

namespace ui {

float Graph::niceCeil(float v, float base) {
    if (!(v > 0)) return 1.f;
    // Limits that keep both loops finite whatever arrives: an infinite sample, a base that does not grow.
    constexpr float kLargest = 1e30f;
    v = std::min(v, kLargest);
    base = base >= 2.f ? std::min(base, kLargest) : 1000.f;
    double unit = 1.0;
    while (v >= unit * base)
        unit *= base;
    while (v < unit && unit > 1e-9)
        unit /= base;
    double m = v / unit;   // 1 <= m < base
    static const double steps[] = {1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 1024};
    for (double s : steps)
        if (m <= s) return (float)(s * unit);
    return (float)(base * unit);
}

float Graph::currentMax() const {
    if (fixedMax > 0) return fixedMax;
    float m = 0;
    for (auto& s : series)
        if (s.data) m = std::max(m, s.data->maxOver(span) * s.scale);
    return niceCeil(std::max(m * 1.08f, minAutoMax), niceBase);
}

Rect Graph::plotRect() const {
    if (compact || !showLabels) return bounds;
    const float lh = Canvas::nominalLineHeight(Font::Small);
    return bounds.inset(0, lh + 2, 0, lh + 2);
}

namespace {

// How far up the plot a value belongs, 0..1; 0 for what is not a number.
float heightShare(float v, float maxV) {
    const float share = v / maxV;
    return share > 0 ? std::min(share, 1.f) : 0.f;
}

// The samples as points, the last one at the right edge. An hour of samples has several to every
// pixel: then only the lowest and the highest of each pixel column are kept, which draws the same
// line from at most two points per column.
void buildPoints(std::vector<Point>& pts, const Canvas& c, const Rect& plot, const Ring& data, size_t span, float maxV,
                 float scale) {
    pts.clear();
    const size_t have = std::min(span, data.size());
    if (have == 0 || span < 2) return;
    const size_t start = data.size() - have;
    const float step = plot.w / (float)(span - 1);
    const float x0 = plot.r() - step * (float)(have - 1);
    auto point = [&](size_t i) {
        return Point{x0 + step * (float)i, plot.b() - heightShare(data.at(start + i) * scale, maxV) * plot.h};
    };
    if (step * c.scale() >= 0.5f) {
        for (size_t i = 0; i < have; ++i)
            pts.push_back(point(i));
        return;
    }
    for (size_t i = 0; i < have;) {
        const Point first = point(i);
        const int column = c.toPx(first.x);
        Point top = first, bottom = first;
        for (++i; i < have; ++i) {
            const Point p = point(i);
            if (c.toPx(p.x) != column) break;
            if (p.y < top.y) top = p;
            if (p.y > bottom.y) bottom = p;
        }
        pts.push_back(top.x <= bottom.x ? top : bottom);
        if (top.x != bottom.x) pts.push_back(top.x <= bottom.x ? bottom : top);
    }
}

// The line, and the wash under it down to the bottom of the plot.
void drawSeries(Canvas& c, std::vector<Point>& pts, const Rect& plot, Color color, bool fill, float washAlpha,
                float width) {
    if (pts.size() < 2) return;
    if (fill) {
        const size_t n = pts.size();
        const float right = pts[n - 1].x, left = pts[0].x;
        pts.push_back(Point{right, plot.b()});
        pts.push_back(Point{left, plot.b()});
        c.polygon(pts.data(), (int)pts.size(), color.alpha(washAlpha));
        pts.resize(n);
    }
    c.polyline(pts.data(), (int)pts.size(), color, width);
}

// How long a time the graph shows.
std::wstring spanCaption(double seconds) {
    const double hours = seconds / 3600;
    if (hours >= 1 && std::abs(hours - std::round(hours)) < 0.05)
        return std::round(hours) == 1 ? std::wstring(words::kOneHour) : tw::format(words::kHours, hours);
    if (seconds >= 120) return tw::format(words::kMinutes, std::round(seconds / 60));
    return tw::format(words::kSeconds, std::round(seconds));
}

}   // namespace

void drawSparkline(Canvas& c, const Rect& r, const Ring& data, size_t span, float maxValue, Color color, bool fill) {
    if (!(maxValue > 0)) maxValue = std::max(1.f, data.maxOver(span) * 1.1f);
    std::vector<Point>& pts = c.pathScratch();
    buildPoints(pts, c, r, data, span, maxValue, 1.f);
    c.pushClip(r.inset(-1, -1));
    drawSeries(c, pts, r, color, fill, 0.12f, 1.25f);
    c.popClip();
}

void Graph::paint(Canvas& c) {
    const Theme& t = c.theme();
    const Rect plot = plotRect();
    if (!(plot.w >= 8) || !(plot.h >= 8)) return;
    const float maxV = currentMax();

    if (!compact) paintGrid(c, plot);
    c.pushClip(plot.inset(-1, -1));
    for (const GraphSeries& s : series) {
        if (!s.data) continue;
        std::vector<Point>& pts = c.pathScratch();
        buildPoints(pts, c, plot, *s.data, span, maxV, s.scale);
        drawSeries(c, pts, plot, s.color, s.fill, compact ? 0.14f : 0.11f, compact ? 1.25f : 2.f);
    }
    c.popClip();
    if (frame) c.stroke(plot, compact ? t.hairline : t.axis.alpha(0.55f), 1);
    if (compact) return;
    if (showLabels) paintLabels(c, plot, maxV);
    if (!hoverEnabled || span < 2) return;
    // (The span can have become shorter since the mouse moved, or the last key was pressed.)
    const Window* w = window();
    if (hoverIndex_ >= 0)
        paintHover(c, plot, maxV, std::min(hoverIndex_, lastIndex()));
    else if (isFocused() && w && w->active())
        paintHover(c, plot, maxV, keyIndex_ >= 0 ? std::min(keyIndex_, lastIndex()) : lastIndex());
}

// Hairlines: quarters horizontally, time divisions vertically.
void Graph::paintGrid(Canvas& c, const Rect& plot) const {
    const Theme& t = c.theme();
    c.fill(plot, t.surface);
    for (int i = 1; i < 4; ++i)
        c.hline(plot.x, plot.r(), plot.y + plot.h * i / 4.f, t.hairline);
    const int vdiv = plot.w > 520 ? 6 : plot.w > 260 ? 4 : 2;
    for (int i = 1; i < vdiv; ++i)
        c.vline(plot.x + plot.w * i / (float)vdiv, plot.y, plot.b(), t.hairline);
}

// The top of the scale above the plot, the time it covers below it.
void Graph::paintLabels(Canvas& c, const Rect& plot, float maxV) const {
    const Theme& t = c.theme();
    const float lh = Canvas::nominalLineHeight(Font::Small);
    const std::wstring top =
        !maxLabelOverride.empty() ? maxLabelOverride : (formatValue ? formatValue(maxV) : tw::fmtCompact(maxV));
    c.text(top, Rect{plot.x, plot.y - lh - 2, plot.w, lh}, t.text2, Font::Small, Align::Right);
    c.text(spanCaption((double)span * intervalSec), Rect{plot.x, plot.b() + 2, plot.w / 2, lh}, t.text2, Font::Small,
           Align::Left);
    c.text(words::kNow, Rect{plot.cx(), plot.b() + 2, plot.w / 2, lh}, t.text2, Font::Small, Align::Right);
}

std::optional<float> Graph::valueAt(const GraphSeries& s, int index) const {
    if (!s.data) return std::nullopt;
    const int have = (int)std::min(span, s.data->size());
    const int at = index - ((int)span - have);   // samples missing on the left
    if (at < 0 || at >= have) return std::nullopt;
    return s.data->at(s.data->size() - (size_t)have + (size_t)at);
}

std::wstring Graph::timeAt(int index) const {
    const float ago = (float)(lastIndex() - index) * intervalSec;
    return ago < 0.5f ? std::wstring(words::kNow) : tw::format(words::kAgo, tw::fmtDurationShort(ago).c_str());
}

// Crosshair, ringed markers and a tooltip listing every series.
void Graph::paintHover(Canvas& c, const Rect& plot, float maxV, int index) const {
    const Theme& t = c.theme();
    const float x = plot.x + plot.w / (float)lastIndex() * (float)index;
    c.vline(x, plot.y, plot.b(), t.axis);
    struct Line {
        std::wstring text;
        Color color;
    };
    std::vector<Line> lines;
    for (const GraphSeries& s : series) {
        const std::optional<float> value = valueAt(s, index);
        if (!value) continue;
        const float raw = *value;
        const Point p{x, plot.b() - heightShare(raw * s.scale, maxV) * plot.h};
        c.circle(p, 5.5f, t.surface);
        c.circle(p, 3.5f, s.color);
        std::wstring val = formatValue ? formatValue(raw) : tw::fmtCompact(raw);
        lines.push_back(Line{s.name.empty() ? val : s.name + L"   " + val, s.color});
    }
    if (lines.empty()) return;

    const std::wstring head = timeAt(index);
    float w = c.textWidth(head, Font::Small);
    for (auto& l : lines)
        w = std::max(w, c.textWidth(l.text, Font::Body) + 16);
    const float lh = 18.f;
    Rect box{x + 12, plot.y + 8, w + 20, 10 + 16 + lh * (float)lines.size() + 4};
    if (box.r() > plot.r() - 4) box.x = x - 12 - box.w;
    if (box.x < plot.x + 4) box.x = plot.x + 4;
    if (box.b() > plot.b() - 4) box.y = std::max(plot.y + 2, plot.b() - 4 - box.h);
    box.x = c.snap(box.x);
    box.y = c.snap(box.y);
    drawPopupBox(c, box, PopupLook{.radius = 6, .fill = t.tooltipBg, .border = t.tooltipBorder, .shadow = 0.20f});
    c.text(head, Rect{box.x + 10, box.y + 6, box.w - 20, 16}, t.text2, Font::Small);
    float y = box.y + 6 + 16 + 2;
    for (auto& l : lines) {
        c.fillRound(Rect{box.x + 10, y + lh / 2 - 4, 8, 8}, 2, l.color);
        c.text(l.text, Rect{box.x + 26, y, box.w - 34, lh}, t.text, Font::Body);
        y += lh;
    }
}

void Graph::onMouseMove(const MouseEvent& e) {
    if (compact || !hoverEnabled || span < 2) return;
    const Rect plot = plotRect();
    int idx = -1;
    if (!plot.empty() && plot.contains(e.pos)) {
        const float step = plot.w / (float)(span - 1);
        idx = std::clamp((int)std::lround((e.pos.x - plot.x) / step), 0, (int)span - 1);
    }
    if (idx != hoverIndex_) {
        hoverIndex_ = idx;
        invalidate();
    }
}

void Graph::onMouseLeave() {
    if (hoverIndex_ != -1) {
        hoverIndex_ = -1;
        invalidate();
    }
}

// ---------------------------------------------------------------- the keyboard, and those who cannot see it
std::wstring Graph::readingAt(int index) const {
    std::wstring all;
    for (const GraphSeries& s : series) {
        const std::optional<float> value = valueAt(s, index);
        if (!value) continue;
        if (!all.empty()) all += L", ";
        if (!s.name.empty()) all += s.name + L" ";
        all += formatValue ? formatValue(*value) : tw::fmtCompact(*value);
    }
    return all.empty() ? std::wstring(words::kNoValue) : all;
}

void Graph::describe(PartInfo& out) const {
    Widget::describe(out);
    const std::wstring reading = readingAt(lastIndex());
    out.name = out.name.empty() ? reading : out.name + L" " + reading;
    out.help = spanCaption((double)span * intervalSec);
    if (focusable()) out.help += words::kGraphKeys;
}

void Graph::onFocus(bool) {
    keyIndex_ = -1;
    invalidate();
}

bool Graph::onKey(const KeyEvent& e) {
    if (!focusable() || e.mods.ctrl || e.mods.alt) return false;
    constexpr int kFar = 10;   // samples for one press of Page Up or Page Down
    const int last = lastIndex(), at = keyIndex_ >= 0 ? std::min(keyIndex_, last) : last;
    int to = at;
    switch (e.vk) {
        case VK_LEFT: to = at - 1; break;
        case VK_RIGHT: to = at + 1; break;
        case VK_PRIOR: to = at - kFar; break;
        case VK_NEXT: to = at + kFar; break;
        case VK_HOME: to = 0; break;
        case VK_END: to = last; break;
        case VK_UP: goToNeighbour(false); return true;
        case VK_DOWN: goToNeighbour(true); return true;
        default: return false;
    }
    to = std::clamp(to, 0, last);
    keyIndex_ = to == last ? -1 : to;
    invalidate();
    if (Window* w = window()) w->announce(readingAt(to) + L", " + timeAt(to));
    return true;
}

void Graph::goToNeighbour(bool next) {
    Window* w = window();
    if (!w || !parent()) return;
    Widget* to = nullptr;
    bool passed = false;   // this one: what comes now stands behind it
    for (const auto& ch : parent()->children()) {
        if (ch.get() == this) {
            if (!next) break;   // (`to` is the last one in front of it)
            passed = true;
            continue;
        }
        if (passed != next || ch->tabGroup() != tabGroup() || !ch->visible || !ch->enabled || !ch->focusable() ||
            ch->bounds.empty())
            continue;
        to = ch.get();
        if (next) break;
    }
    if (to) w->setFocus(to);
}

}   // namespace ui
