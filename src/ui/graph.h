// Time-series chart: shared single axis, hairline grid, 2px lines with a light area wash,
// crosshair + tooltip on hover - or, with the keyboard on it, at the time the arrow keys have gone to.
#pragma once

#include "core/ring.h"
#include "ui/widget.h"

namespace ui {

using tw::Ring;   // the samples a graph is drawn from

// One line of a graph. Its samples are evenly spaced, one every Graph::intervalSec, and the last one
// is "now": whoever fills the ring sees to that, also after a pause or a change of speed, so that a
// place on the time axis follows from a sample's position alone.
struct GraphSeries {
    // Shared, so that the samples are there for as long as a graph shows them, whatever becomes of
    // the process or the device they are about. Filled on the UI thread. Null: there are none.
    std::shared_ptr<const Ring> data;
    Color color;
    std::wstring name;
    bool fill = true;
    float scale = 1.f;   // multiplier applied to samples (normalised mode)
};

class Graph : public Widget {
public:
    std::vector<GraphSeries> series;
    size_t span = 60;          // samples shown
    float intervalSec = 1.f;   // seconds per sample
    float fixedMax = 100.f;    // > 0 fixed scale; <= 0 automatic
    float minAutoMax = 1.f;
    float niceBase = 1000.f;   // 1024 for byte quantities
    std::function<std::wstring(float)> formatValue;
    std::wstring maxLabelOverride;   // shown instead of the formatted max
    bool compact = false;            // tile mode: no labels, no hover, thin line
    bool showLabels = true;          // scale + time span captions
    bool hoverEnabled = true;
    bool frame = true;

    float currentMax() const;
    void paint(Canvas& c) override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseLeave() override;

    // The keyboard: left and right go through the values (Home: the oldest; End: now). The graphs that
    // stand together are one stop for Tab, and up and down go from one to the other: a page can show a
    // hundred of them, one for every processor.
    bool focusable() const override { return !compact && hoverEnabled && span >= 2; }
    bool focusOnClick() const override { return false; }
    const void* tabGroup() const override { return parent(); }
    void onFocus(bool focused) override;
    bool onKey(const KeyEvent& e) override;
    FocusCue focusCue() const override { return FocusCue{bounds, 3}; }
    // What a screen reader calls it is its present reading: "Processor 37 %".
    Role role() const override { return Role::Graph; }
    void describe(PartInfo& out) const override;

    // Rounds a value up to a "nice" axis maximum (1-2-5 steps in the given base).
    static float niceCeil(float v, float base);

private:
    Rect plotRect() const;
    void paintGrid(Canvas& c, const Rect& plot) const;
    void paintLabels(Canvas& c, const Rect& plot, float maxV) const;
    void paintHover(Canvas& c, const Rect& plot, float maxV, int index) const;
    // Indices of a sample within the span: 0 is the oldest place shown, span - 1 is now.
    std::optional<float> valueAt(const GraphSeries& s, int index) const;   // nothing: there is no sample that old
    std::wstring readingAt(int index) const;   // of every line: "Read 3 MB/s, Write 12 KB/s"
    std::wstring timeAt(int index) const;      // "now", "12 s ago"
    int lastIndex() const { return (int)span - 1; }
    void goToNeighbour(bool next);
    int hoverIndex_ = -1;   // where the pointer is, -1 = not on the plot
    int keyIndex_ = -1;     // where the arrow keys have gone to, -1 = stays at "now"
};

// Draws a tiny sparkline (used by tiles and status bar).
void drawSparkline(Canvas& c, const Rect& r, const Ring& data, size_t span, float maxValue, Color color,
                   bool fill = true);

}   // namespace ui
