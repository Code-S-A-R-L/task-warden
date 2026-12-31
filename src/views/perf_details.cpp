#include "views/perf_details.h"

#include <cmath>

#include "views/severity.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {
// from one row of figures to the next, and between two in a row
constexpr float kFigureRow = 52, kFigureGap = 26;
constexpr float kFigureLabel = 16, kFigureValue = 28;   // heights of the two lines of a figure
constexpr float kFactLine = 19;
constexpr float kPartsTitle = 20, kPartsBar = 28, kPartsKey = 19;
constexpr float kVolumeRow = 24, kVolumeText = 190;   // "123 GB free of 456 GB"
}   // namespace

float DetailsPanel::arrange(Canvas& c, const DeviceDetails& details, float width) {
    texts_.clear();
    meters_.clear();
    swatches_.clear();
    width_ = width;
    figuresTop_ = figuresRight_ = bottom_ = 0;
    if (!details.parts.empty()) arrangeParts(c, details);
    arrangeFigures(c, details);
    if (!details.volumes.empty()) arrangeVolumes(details);
    if (!details.facts.empty()) arrangeFacts(c, details);
    return bottom_;
}

// One whole split into parts: widths in proportion, the amount printed inside where it fits, and a key underneath.
void DetailsPanel::arrangeParts(Canvas& c, const DeviceDetails& d) {
    double total = 0;
    for (const auto& p : d.parts)
        total += (double)p.bytes;
    texts_.push_back({d.partsTitle, Rect{0, 0, width_, kPartsTitle - 2}, Font::Small, false});
    float x = 0;
    for (const auto& p : d.parts) {
        const float w = total > 0 ? (float)((double)p.bytes / total) * width_ : 0.f;
        if (w < 1.f) continue;
        const Rect piece{x, kPartsTitle, std::max(0.f, w - 2), kPartsBar};   // the background shows between two parts
        std::wstring label = fmtBytes(p.bytes);
        if (c.textWidth(label, Font::SmallBold) + 14 >= piece.w) label.clear();
        swatches_.push_back({piece, 4, p.series, p.unused, std::move(label)});
        x += w;
    }
    const float keyY = kPartsTitle + kPartsBar + 6;
    x = 0;
    for (const auto& p : d.parts) {
        swatches_.push_back({Rect{x, keyY + 5, 9, 9}, 2, p.series, p.unused, L""});
        const float w = c.textWidth(p.name, Font::Small);
        texts_.push_back({p.name, Rect{x + 15, keyY, w + 2, kPartsKey}, Font::Small, false});
        x += w + 36;
    }
    figuresTop_ = bottom_ = keyY + 30;
}

// Figures flow left to right and wrap when the pane is too narrow for the next one.
void DetailsPanel::arrangeFigures(Canvas& c, const DeviceDetails& d) {
    float x = 0, y = figuresTop_;
    for (const auto& f : d.figures) {
        const float w =
            std::max({f.minWidth, c.textWidth(f.label, Font::Small) + 8, c.textWidth(f.value, Font::Title) + 8});
        if (f.startsRow || (x > 0 && x + w > width_)) {
            x = 0;
            y += kFigureRow;
        }
        texts_.push_back({f.label, Rect{x, y, w, kFigureLabel}, Font::Small, false});
        texts_.push_back({f.value, Rect{x, y + kFigureLabel, w, kFigureValue}, Font::Title, true});
        figuresRight_ = std::max(figuresRight_, x + w);
        bottom_ = std::max(bottom_, y + kFigureLabel + kFigureValue);
        x += w + kFigureGap;
    }
}

void DetailsPanel::arrangeVolumes(const DeviceDetails& d) {
    float y = bottom_ + 18;
    const float nameW = std::min(230.f, std::max(90.f, width_ * 0.34f));
    for (const auto& v : d.volumes) {
        texts_.push_back({v.name, Rect{0, y, nameW, 20}, Font::Body, true});
        const Rect track{nameW + 6, y + 7, std::clamp(width_ - nameW - 6 - 12 - kVolumeText, 40.f, 260.f), 6};
        const u64 used = v.total > v.free ? v.total - v.free : 0;
        meters_.push_back({track, v.total ? (float)(100.0 * (double)used / (double)v.total) : 0.f});
        texts_.push_back({format(L"%s free of %s", fmtBytes(v.free).c_str(), fmtBytes(v.total).c_str()),
                          Rect{track.r() + 12, y, kVolumeText, 20}, Font::Body, false});
        y += kVolumeRow;
    }
    bottom_ = y;
}

void DetailsPanel::arrangeFacts(Canvas& c, const DeviceDetails& d) {
    float labelW = 0, valueW = 0;
    for (const auto& f : d.facts) {
        labelW = std::max(labelW, c.textWidth(f.label, Font::Body));
        valueW = std::max(valueW, c.textWidth(f.value, Font::Body));
    }
    labelW += 18;   // space between a label and its value
    auto place = [&](const DeviceDetails::Fact& f, float x, float y, float w) {
        texts_.push_back({f.label, Rect{x, y, labelW, kFactLine}, Font::Body, false});
        texts_.push_back({f.value, Rect{x + labelW, y, w - labelW, kFactLine}, Font::Body, true});
    };
    // Beside the figures when there is room for the labels and a useful part of the values (the
    // start is rounded so it does not move as the figures change width)...
    const float sideX = std::max(std::ceil((figuresRight_ + 28) / 16.f) * 16.f, width_ * 0.52f);
    if (width_ - sideX >= labelW + std::min(valueW, 96.f)) {
        float y = figuresTop_;
        for (const auto& f : d.facts) {
            place(f, sideX, y, width_ - sideX);
            y += kFactLine;
        }
        bottom_ = std::max(bottom_, y);
        return;
    }
    // ...otherwise under them, in as many columns as fit, filled top to bottom.
    const float gap = 28;
    const int cols = std::clamp((int)((width_ + gap) / (labelW + std::min(valueW, 150.f) + gap)), 1, 3);
    const float w = (width_ - gap * (float)(cols - 1)) / (float)cols;
    const int rows = ((int)d.facts.size() + cols - 1) / cols;
    const float top = bottom_ + 12;
    for (int i = 0; i < (int)d.facts.size(); ++i)
        place(d.facts[(size_t)i], (float)(i / rows) * (w + gap), top + (float)(i % rows) * kFactLine, w);
    bottom_ = top + (float)rows * kFactLine;
}

void DetailsPanel::paint(Canvas& c, Point origin) const {
    const Theme& t = c.theme();
    for (const Swatch& s : swatches_) {
        const Rect at = s.at.offset(origin.x, origin.y);
        c.fillRound(at, s.radius,
                    !s.unused ? t.series[s.series]
                    : t.dark  ? Color::hex(0x4a4a4a)
                              : Color::hex(0xcfcfcf));
        if (s.label.empty()) continue;
        // light grey is the one fill that needs dark text
        const Color ink = s.unused && !t.dark ? Color::hex(0x0b0b0b) : Color::hex(0xffffff);
        c.text(s.label, Rect{at.x + 7, at.y, at.w - 10, at.h - 1}, ink, Font::SmallBold);
    }
    for (const Meter& m : meters_) {
        // The fill carries the severity, the track is a lighter step of the same hue.
        const Rect track = m.track.offset(origin.x, origin.y);
        const Color color = statusColorFor(t, m.percent);
        c.fillRound(track, 3, color.alpha(0.22f));
        c.fillRound(Rect{track.x, track.y, std::max(3.f, track.w * m.percent / 100.f), track.h}, 3, color);
    }
    for (const Text& text : texts_)
        c.text(text.text, text.at.offset(origin.x, origin.y), text.strong ? t.text : t.text2, text.font);
}

}   // namespace app
