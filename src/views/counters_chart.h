// The chart of the Counters page. It looks like ui::Graph and differs in what it draws: a sample is
// placed by the time it was taken, whatever the update speed was then, and where a counter had no
// value its line has a gap. The values shown under the pointer - or, with the keyboard on it, at the
// sample the arrow keys have gone to - are the exact ones.
#pragma once

#include "core/counters_series.h"
#include "ui/widget.h"

namespace app {

class CounterChart : public ui::Widget {
public:
    struct Line {
        // (shared, so that it can be drawn whatever becomes of the counter)
        std::shared_ptr<const tw::CounterSeries> series;
        ui::Color color;
        std::wstring name;
    };
    std::vector<Line> lines;
    double seconds = 60;       // what the width of the chart stands for
    double newest = 0;         // the time at its right edge: when the latest sample was taken
    bool normalized = false;   // each line is a share of its own peak on show; otherwise all share one axis
    std::function<std::wstring(double)> formatValue;

    void paint(ui::Canvas& c) override;
    void onMouseMove(const ui::MouseEvent& e) override;
    void onMouseLeave() override;

    // The keyboard goes through the samples as it does on a ui::Graph: left and right to the next one,
    // Page Up and Page Down further, Home to the oldest on show, End to the latest.
    bool focusable() const override { return !lines.empty(); }
    bool focusOnClick() const override { return false; }
    void onFocus(bool focused) override;
    bool onKey(const ui::KeyEvent& e) override;
    ui::FocusCue focusCue() const override { return ui::FocusCue{bounds, 3}; }
    ui::Role role() const override { return ui::Role::Graph; }
    void describe(ui::PartInfo& out) const override;   // its name has the latest value of every line

private:
    ui::Rect plotRect() const;
    double oldest() const { return newest - seconds; }
    double topOf(const Line& line) const;   // the value at the upper edge
    void paintLine(ui::Canvas& c, const ui::Rect& plot, const Line& line, double top);
    // The time of the sample nearest to a place on the plot. All counters are sampled together, so it
    // is the same for every line. Nothing: there is no sample there, or `x` is not on the plot.
    std::optional<double> sampleAt(const ui::Rect& plot, float x) const;
    void paintHover(ui::Canvas& c, const ui::Rect& plot, double at, double sharedTop);

    // The same by going from one to the next.
    enum class End { Oldest, Latest };
    std::optional<double> sampleAtEnd(End which) const;   // of those on show; nothing: there are none
    double sampleBeside(double at, bool later) const;     // `at` itself: there is none beyond it
    double samplesFrom(double at, int steps) const;       // so many later (negative: earlier), as far as there are any
    std::optional<double> keyboardAt() const;             // the sample the keyboard is on; nothing: there are none

    std::wstring textOf(double value) const;
    std::wstring readingAt(double at) const;   // of every line: "% Processor Time 12.5, Pages/sec 0"
    std::wstring timeText(double at) const;    // "now", "12 s ago"
    std::wstring spanText() const;             // how long a time the chart shows

    // when the sample was taken that the arrow keys have gone to; nothing: the latest
    std::optional<double> keyAt_;
    float hoverX_ = -1;               // where the pointer is; < 0: not over the plot
    std::vector<ui::Point> points_;   // scratch
};

}   // namespace app
