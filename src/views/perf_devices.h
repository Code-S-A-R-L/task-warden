// What the Performance page shows for each kind of device. One class per kind says which devices of
// that kind there are, and what goes on their tile, in the heading, in the graphs and under them;
// the page (performance_view.cpp) arranges and draws it. Another kind of device is another class here.
#pragma once

#include <array>

#include "core/process.h"
#include "ui/graph.h"
#include "views/pages.h"
#include "views/series.h"

namespace app {

using tw::u32;
using tw::u64;

struct Device {
    DeviceType type = DeviceType::Cpu;
    int ordinal = 0;   // position among devices of the same type
    // Which one of its type: what Windows tells such devices apart by.
    u32 disk = 0;      // Disk: its number
    u64 adapter = 0;   // Network, Gpu: the LUID
    bool operator==(const Device& o) const { return type == o.type && disk == o.disk && adapter == o.adapter; }
};

// Where the numbers come from: the sample they are taken from, and the series the graphs draw.
struct DeviceSource {
    DeviceSource(const tw::Snapshot& snap, PerfSeries& series);
    const tw::SystemStats& stats;
    const tw::ProcTotals& totals;
    const tw::SystemInfo& info;   // (an empty one when the sample came without)
    PerfSeries& series;
};

struct DeviceTile {
    std::wstring title, detail;
    wchar_t glyph = 0;
    const tw::Ring* history = nullptr;   // the small graph; null: nothing recorded yet
    float fullScale = 100;               // 0: whatever its highest sample is
    ui::Series series = ui::Series::Blue;
};

struct DeviceHeading {
    std::wstring name, model;
};

// Where a graph goes. Graphs in the same place share its width, except the cells (one graph per
// logical processor), which make a grid.
enum class GraphPlace { Main, Below, Engines, Memory, Cells };

struct DeviceGraph {
    struct Line {
        const tw::Ring* data = nullptr;   // one of the rings in DeviceSource::series, which the graph then shares
        ui::Series series = ui::Series::Blue;
        const wchar_t* name = L"";
        bool fill = true;
    };
    std::wstring title;
    GraphPlace place = GraphPlace::Main;
    std::vector<Line> lines;
    bool labels = true;                        // scale and time span around the plot
    float fullScale = 100;                     // 0: grows with the samples...
    float leastScale = 1;                      // ...but is never less than this
    float unitBase = 1000;                     // 1024 for bytes
    std::wstring (*format)(float) = nullptr;   // null: per cent
    std::wstring topLabel;                     // shown for the full scale instead of the formatted value
};

struct GraphOptions {
    bool perCore = false;   // one graph per logical processor instead of one for all
    bool kernelTime = true;
    bool operator==(const GraphOptions&) const = default;
};

// The figures under the graphs. Arranged and drawn by DetailsPanel (perf_details.h).
struct DeviceDetails {
    struct Part {   // one part of a bar that shows what a whole is made of
        const wchar_t* name;
        u64 bytes;
        ui::Series series;
        bool unused = false;   // the part nothing is in: grey instead of the series' colour
    };
    struct Figure {
        const wchar_t* label;
        std::wstring value;
        float minWidth;
        bool startsRow;
    };
    struct Fact {
        const wchar_t* label;
        std::wstring value;
    };
    struct Volume {
        std::wstring name;
        u64 total, free;
    };
    const wchar_t* partsTitle = L"";
    std::vector<Part> parts;
    std::vector<Figure> figures;
    std::vector<Volume> volumes;
    std::vector<Fact> facts;

    static constexpr float kFigureWidth = 96, kWideFigure = 130, kWidestFigure = 150;
    void figure(const wchar_t* label, std::wstring value, float minWidth = kFigureWidth) {
        figures.push_back({label, std::move(value), minWidth, nextStartsRow_});
        nextStartsRow_ = false;
    }
    void row() { nextStartsRow_ = true; }                   // the next figure starts a new row
    void fact(const wchar_t* label, std::wstring value) {   // one that is not known (empty) is left out
        if (!value.empty()) facts.push_back({label, std::move(value)});
    }

private:
    bool nextStartsRow_ = false;
};

class DeviceKind {
public:
    virtual ~DeviceKind() = default;
    // Adds the devices of this kind that the sample has.
    virtual void list(const tw::SystemStats& stats, std::vector<Device>& out) const = 0;
    // The rest is about one device. One that is not in the sample gives texts without content.
    virtual DeviceTile tile(const DeviceSource& from, const Device& device) const = 0;
    virtual DeviceHeading heading(const DeviceSource& from, const Device& device) const = 0;
    virtual std::vector<DeviceGraph> graphs(const DeviceSource& from, const Device& device,
                                            const GraphOptions& options) const = 0;
    // The amounts that stand at the top of the graphs: when one changes the graphs are set up anew.
    virtual std::array<u64, 2> graphScales(const DeviceSource&, const Device&) const { return {}; }
    virtual DeviceDetails details(const DeviceSource& from, const Device& device) const = 0;
    // Height kept for the details, so that the graphs are the same size with one figure more or less.
    virtual float usualDetailsHeight() const = 0;
};
const DeviceKind& deviceKind(DeviceType type);
std::vector<Device> listDevices(const tw::SystemStats& stats);   // of every kind, in the order the page shows them

}   // namespace app
