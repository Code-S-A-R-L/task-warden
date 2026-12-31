// The block of figures and facts under the graphs of the Performance page: a composition bar, large
// figures that wrap where the pane ends, meters for volumes, and a list of facts beside the figures
// or, where there is no room, under them in columns.
#pragma once

#include "views/perf_devices.h"

namespace app {

class DetailsPanel {
public:
    // Works out where everything goes in a pane that wide, and returns the height it takes. Draws nothing.
    float arrange(ui::Canvas& c, const DeviceDetails& details, float width);
    // Draws what was arranged last, with its top left corner at `origin`.
    void paint(ui::Canvas& c, ui::Point origin) const;

private:
    struct Text {
        std::wstring text;
        ui::Rect at;
        ui::Font font;
        bool strong;   // primary ink; otherwise secondary
    };
    struct Meter {
        ui::Rect track;
        float percent;
    };
    struct Swatch {   // a piece of the composition bar, or its key
        ui::Rect at;
        float radius;
        ui::Series series;
        bool unused;
        std::wstring label;   // printed inside
    };
    void arrangeParts(ui::Canvas& c, const DeviceDetails& d);
    void arrangeFigures(ui::Canvas& c, const DeviceDetails& d);
    void arrangeVolumes(const DeviceDetails& d);
    void arrangeFacts(ui::Canvas& c, const DeviceDetails& d);

    // Everything in coordinates of the block.
    std::vector<Text> texts_;
    std::vector<Meter> meters_;
    std::vector<Swatch> swatches_;
    float width_ = 0;
    float figuresTop_ = 0, figuresRight_ = 0;   // where the figures start and how far they reach
    float bottom_ = 0;                          // of what has been placed so far
};

}   // namespace app
