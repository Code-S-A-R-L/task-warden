#include "views/counters_chart.h"

#include <cmath>

#include "ui/graph.h"
#include "ui/graph_words.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

constexpr float kLineWidth = 2.f;
constexpr float kLabelGap = 2.f;   // between the plot and the labels above and below it

float yOf(const Rect& plot, double value, double top) {
    return plot.b() - (float)std::clamp(value / top, 0.0, 1.0) * plot.h;
}

// The sample taken nearest to a time; size(): there are none.
size_t nearest(const CounterSeries& s, double at) {
    const size_t after = s.firstSince(at);
    if (after == s.size()) return after ? after - 1 : after;
    return after && at - s[after - 1].at < s[after].at - at ? after - 1 : after;
}

// What the counter's value was in the sample taken at that very time. Nothing: it had not been added yet.
std::optional<double> valueAt(const CounterSeries& s, double at) {
    const size_t i = nearest(s, at);
    if (i == s.size() || s[i].at != at) return std::nullopt;
    return s[i].value;
}

}   // namespace

Rect CounterChart::plotRect() const {
    const float label = Canvas::nominalLineHeight(Font::Small) + kLabelGap;
    return bounds.inset(0, label, 0, label);
}

double CounterChart::topOf(const Line& line) const {
    const double peak = line.series->peakSince(oldest());
    return peak > 0 ? peak : 1;
}

void CounterChart::paint(Canvas& c) {
    const Theme& t = c.theme();
    const Rect plot = plotRect();
    if (plot.w < 8 || plot.h < 8) return;

    double sharedTop = 1;
    if (!normalized) {
        double peak = 0;
        for (const Line& line : lines)
            peak = std::max(peak, line.series->peakSince(oldest()));
        sharedTop = Graph::niceCeil((float)std::clamp(peak * 1.08, 1.0, 1e30), 1000.f);
    }

    c.fill(plot, t.surface);
    // Hairline grid: quarters horizontally, time divisions vertically.
    for (int i = 1; i < 4; ++i)
        c.hline(plot.x, plot.r(), plot.y + plot.h * (float)i / 4.f, t.hairline);
    const int divisions = plot.w > 520 ? 6 : plot.w > 260 ? 4 : 2;
    for (int i = 1; i < divisions; ++i)
        c.vline(plot.x + plot.w * (float)i / (float)divisions, plot.y, plot.b(), t.hairline);

    c.pushClip(plot.inset(-1, -1));
    for (const Line& line : lines)
        paintLine(c, plot, line, normalized ? topOf(line) : sharedTop);
    c.popClip();
    c.stroke(plot, t.axis.alpha(0.55f), 1);

    const float height = Canvas::nominalLineHeight(Font::Small);
    const std::wstring top = normalized ? L"peak" : formatValue ? formatValue(sharedTop) : fmtCompact(sharedTop);
    c.text(top, Rect{plot.x, plot.y - height - kLabelGap, plot.w, height}, t.text2, Font::Small, Align::Right);
    c.text(spanText(), Rect{plot.x, plot.b() + kLabelGap, plot.w / 2, height}, t.text2, Font::Small, Align::Left);
    c.text(words::kNow, Rect{plot.cx(), plot.b() + kLabelGap, plot.w / 2, height}, t.text2, Font::Small, Align::Right);

    const Window* w = window();
    std::optional<double> at = sampleAt(plot, hoverX_);
    if (!at && isFocused() && w && w->active()) at = keyboardAt();
    if (at) paintHover(c, plot, *at, sharedTop);
}

void CounterChart::paintLine(Canvas& c, const Rect& plot, const Line& line, double top) {
    const CounterSeries& s = *line.series;
    // One sample before the left edge, so that the line comes in from there.
    size_t i = s.firstSince(oldest());
    if (i) --i;

    points_.clear();
    auto flush = [&] {
        if (points_.size() == 1)
            c.circle(points_[0], kLineWidth / 2 + 0.5f, line.color);   // a value between two gaps
        else if (points_.size() > 1)
            c.polyline(points_.data(), (int)points_.size(), line.color, kLineWidth);
        points_.clear();
    };
    // Where many samples fall on one pixel, only the lowest and the highest of them can be seen.
    const float pixel = c.onePx();
    float column = 0, low = 0, high = 0;
    bool open = false;
    auto closeColumn = [&] {
        if (!open) return;
        points_.push_back(Point{column, low});
        if (high != low) points_.push_back(Point{column, high});
        open = false;
    };
    for (; i < s.size(); ++i) {
        if (std::isnan(s[i].value)) {
            closeColumn();
            flush();
            continue;
        }
        const float x = plot.r() - (float)((newest - s[i].at) / seconds) * plot.w, y = yOf(plot, s[i].value, top);
        if (open && x - column < pixel) {
            low = std::max(low, y);   // (y grows downwards)
            high = std::min(high, y);
            continue;
        }
        closeColumn();
        column = x;
        low = high = y;
        open = true;
    }
    closeColumn();
    flush();
}

std::optional<double> CounterChart::sampleAt(const Rect& plot, float x) const {
    if (x < plot.x || x > plot.r() || plot.w <= 0) return std::nullopt;
    const double pointed = newest - (double)((plot.r() - x) / plot.w) * seconds;
    std::optional<double> at;
    for (const Line& line : lines) {
        const CounterSeries& s = *line.series;
        const size_t i = nearest(s, pointed);
        if (i == s.size() || s[i].at < oldest()) continue;
        if (!at || std::abs(s[i].at - pointed) < std::abs(*at - pointed)) at = s[i].at;
    }
    return at;
}

// Crosshair, a marker on every line, and what each counter's value was at that time.
void CounterChart::paintHover(Canvas& c, const Rect& plot, double at, double sharedTop) {
    const Theme& t = c.theme();
    const float x = plot.r() - (float)((newest - at) / seconds) * plot.w;
    c.vline(x, plot.y, plot.b(), t.axis);
    struct Entry {
        std::wstring text;
        Color color;
    };
    std::vector<Entry> entries;
    for (const Line& line : lines) {
        const std::optional<double> value = valueAt(*line.series, at);
        if (!value) continue;
        if (!std::isnan(*value)) {
            const Point p{x, yOf(plot, *value, normalized ? topOf(line) : sharedTop)};
            c.circle(p, 5.5f, t.surface);
            c.circle(p, 3.5f, line.color);
        }
        entries.push_back(Entry{line.name + L"   " + textOf(*value), line.color});
    }

    const std::wstring head = timeText(at);
    constexpr float kEntryHeight = 18.f, kHeadHeight = 16.f, kPad = 10.f;
    constexpr float kSwatch = 8.f, kEdge = 4.f, kFromPointer = 12.f;
    float width = c.textWidth(head, Font::Small);
    for (const Entry& e : entries)
        width = std::max(width, c.textWidth(e.text, Font::Body) + 2 * kSwatch);
    Rect box{x + kFromPointer, plot.y + 8, width + 2 * kPad,
             kPad + kHeadHeight + kEntryHeight * (float)entries.size() + kEdge};
    if (box.r() > plot.r() - kEdge) box.x = x - kFromPointer - box.w;
    if (box.x < plot.x + kEdge) box.x = plot.x + kEdge;
    if (box.b() > plot.b() - kEdge) box.y = std::max(plot.y + 2, plot.b() - kEdge - box.h);
    box.x = c.snap(box.x);
    box.y = c.snap(box.y);
    drawPopupBox(c, box, PopupLook{.radius = 6, .fill = t.tooltipBg, .border = t.tooltipBorder, .shadow = 0.20f});
    c.text(head, Rect{box.x + kPad, box.y + 6, box.w - 2 * kPad, kHeadHeight}, t.text2, Font::Small);
    float y = box.y + 6 + kHeadHeight + 2;
    for (const Entry& e : entries) {
        c.fillRound(Rect{box.x + kPad, y + (kEntryHeight - kSwatch) / 2, kSwatch, kSwatch}, 2, e.color);
        c.text(e.text, Rect{box.x + kPad + 2 * kSwatch, y, box.w - 2 * kPad - 2 * kSwatch + 2, kEntryHeight}, t.text,
               Font::Body);
        y += kEntryHeight;
    }
}

void CounterChart::onMouseMove(const MouseEvent& e) {
    const Rect plot = plotRect();
    const std::optional<double> before = sampleAt(plot, hoverX_);
    hoverX_ = plot.contains(e.pos) ? e.pos.x : -1;
    if (sampleAt(plot, hoverX_) != before) invalidate();   // (a frame only when another sample is pointed at)
}

void CounterChart::onMouseLeave() {
    if (hoverX_ < 0) return;
    hoverX_ = -1;
    invalidate();
}

// ================================================================ in words
std::wstring CounterChart::textOf(double value) const {
    if (std::isnan(value)) return L"no data";
    return formatValue ? formatValue(value) : fmtCompact(value);
}

std::wstring CounterChart::readingAt(double at) const {
    std::wstring all;
    for (const Line& line : lines) {
        const std::optional<double> value = valueAt(*line.series, at);
        if (!value) continue;
        if (!all.empty()) all += L", ";
        all += line.name + L" " + textOf(*value);
    }
    return all.empty() ? std::wstring(words::kNoValue) : all;
}

std::wstring CounterChart::timeText(double at) const {
    const double ago = newest - at;
    return ago < 0.5 ? std::wstring(words::kNow) : format(words::kAgo, fmtDurationShort(ago).c_str());
}

std::wstring CounterChart::spanText() const {
    if (seconds == 3600) return words::kOneHour;
    return seconds >= 120 ? format(words::kMinutes, seconds / 60) : format(words::kSeconds, seconds);
}

void CounterChart::describe(PartInfo& out) const {
    Widget::describe(out);
    const std::optional<double> latest = sampleAtEnd(End::Latest);
    if (!out.name.empty()) out.name += L": ";
    out.name += latest ? readingAt(*latest) : std::wstring(words::kNoValue);
    out.help = spanText() + L". Left and right go through the values";
}

// ================================================================ the keyboard
std::optional<double> CounterChart::sampleAtEnd(End which) const {
    const bool latest = which == End::Latest;
    std::optional<double> found;
    for (const Line& line : lines) {
        const CounterSeries& s = *line.series;
        const size_t first = s.firstSince(oldest());
        if (first == s.size()) continue;
        const double at = s[latest ? s.size() - 1 : first].at;
        if (!found || (latest ? at > *found : at < *found)) found = at;
    }
    return found;
}

double CounterChart::sampleBeside(double at, bool later) const {
    std::optional<double> found;
    for (const Line& line : lines) {
        const CounterSeries& s = *line.series;
        size_t i = s.firstSince(at);
        if (later) {
            while (i < s.size() && s[i].at <= at)
                ++i;   // (where a gap begins, two samples have the same time)
            if (i == s.size()) continue;
        } else {
            if (i == 0 || s[i - 1].at < oldest()) continue;
            --i;
        }
        if (!found || std::abs(s[i].at - at) < std::abs(*found - at)) found = s[i].at;
    }
    return found.value_or(at);
}

double CounterChart::samplesFrom(double at, int steps) const {
    for (int i = 0; i < std::abs(steps); ++i)
        at = sampleBeside(at, steps > 0);
    return at;
}

// (While the chart moves on, the sample the arrow keys have gone to can leave it on the left.)
std::optional<double> CounterChart::keyboardAt() const {
    if (!keyAt_) return sampleAtEnd(End::Latest);
    return *keyAt_ >= oldest() ? keyAt_ : sampleAtEnd(End::Oldest);
}

void CounterChart::onFocus(bool) {
    keyAt_.reset();
    invalidate();
}

bool CounterChart::onKey(const KeyEvent& e) {
    const std::optional<double> at = keyboardAt(), latest = sampleAtEnd(End::Latest);
    if (!at || !latest || e.mods.ctrl || e.mods.alt) return false;
    constexpr int kFar = 10;   // samples for one press of Page Up or Page Down
    double to = *at;
    switch (e.vk) {
        case VK_LEFT: to = samplesFrom(*at, -1); break;
        case VK_RIGHT: to = samplesFrom(*at, 1); break;
        case VK_PRIOR: to = samplesFrom(*at, -kFar); break;
        case VK_NEXT: to = samplesFrom(*at, kFar); break;
        case VK_HOME: to = sampleAtEnd(End::Oldest).value_or(*at); break;
        case VK_END: to = *latest; break;
        default: return false;
    }
    keyAt_.reset();
    if (to != *latest) keyAt_ = to;
    invalidate();
    if (Window* w = window()) w->announce(readingAt(to) + L", " + timeText(to));
    return true;
}

}   // namespace app
