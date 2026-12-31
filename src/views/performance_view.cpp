// Performance page: one tile per device on the left, detailed graphs and statistics on the right.
// History is kept for an hour (at one update a second), with a selectable window and hover
// read-outs on every graph. What there is to show for each kind of device is in perf_devices.h.
#include "ui/graph.h"
#include "views/grid_util.h"
#include "views/pages.h"
#include "views/perf_cells.h"
#include "views/perf_details.h"
#include "views/perf_devices.h"
#include "views/perf_time_range.h"

#include <cmath>

namespace app {

using namespace tw;
using namespace ui;

namespace {

// ---------------------------------------------------------------- device list
// The keyboard is always on the device that is shown: an arrow key goes to the next one and shows that.
class DeviceList : public ItemGroup {
public:
    struct Entry {
        Device device;
        DeviceTile tile;
    };
    std::function<void(const Device&)> onSelect;

    DeviceList() {
        scriptId = L"performance.devices";
        accessName = L"Devices";
    }

    // `current`: the device the page shows; it need not be among the entries.
    void setItems(std::vector<Entry> entries, const Device& current) {
        const bool another = !(current == current_), moreOrLess = entries.size() != entries_.size();
        entries_ = std::move(entries);
        current_ = current;
        clampScroll();
        if (moreOrLess) accessChanged(AccessChange::Rows);
        if (another) accessChanged(AccessChange::Selection);
        invalidate();
    }

    void reveal(const Device& device) { revealItem(indexOf(device)); }

    void layout() override { clampScroll(); }
    void paint(Canvas& c) override;

    // ItemGroup
    int itemCount() const override { return static_cast<int>(entries_.size()); }
    void describeItem(int index, Item& out) const override {
        const Entry& e = entries_[(size_t)index];
        out.name = e.tile.title;
        out.status = e.tile.detail;
        out.bounds = tileRect(index);
        out.selected = e.device == current_;
    }
    void chooseItem(int index) override { select(index); }
    void revealItem(int index) override {
        if (index < 0) return;
        const float top = (float)index * kTile;
        if (top < scroll_)
            scroll_ = top;
        else if (top + kTile + 2 * kMargin > scroll_ + bounds.h)
            scroll_ = top + kTile + 2 * kMargin - bounds.h;
        clampScroll();
        invalidate();
    }
    u64 itemKey(int index) const override { return keyOf(entries_[(size_t)index].device); }
    int itemOfKey(u64 key) const override {
        const auto at =
            std::find_if(entries_.begin(), entries_.end(), [key](const Entry& e) { return keyOf(e.device) == key; });
        return at == entries_.end() ? -1 : static_cast<int>(at - entries_.begin());
    }
    bool vertical() const override { return true; }
    Role role() const override { return Role::List; }
    Role itemRole(int) const override { return Role::ListItem; }
    void actOn(const Part& part, PartAction what) override {
        const int index = indexOfPart(part);
        if (what != PartAction::Focus || index < 0) {
            ItemGroup::actOn(part, what);
            return;
        }
        if (Window* w = window()) w->setFocus(this);
        select(index);
    }

    bool focusable() const override { return true; }
    bool focusOnClick() const override { return true; }
    FocusCue focusCue() const override { return {}; }   // (it draws its own)

    bool onMouseDown(const MouseEvent& e) override {
        if (e.button != MouseButton::Left) return false;
        select(indexAt(e.pos));
        return true;
    }
    void onMouseMove(const MouseEvent& e) override {
        int i = indexAt(e.pos);
        if (i != hot_) {
            hot_ = i;
            invalidate();
        }
    }
    void onMouseLeave() override {
        hot_ = -1;
        invalidate();
    }
    bool onWheel(const MouseEvent&, float, float dy) override {
        scroll_ -= dy * kTile;
        clampScroll();
        invalidate();
        return true;
    }
    bool onKey(const KeyEvent& e) override {
        // (Ctrl+Page Up and Page Down go through the pages of the program)
        if (e.mods.ctrl || e.mods.alt) return false;
        const int n = itemCount(), page = std::max(1, (int)(bounds.h / kTile) - 1);
        const int at = indexOf(current_);
        int to;
        switch (e.vk) {
            case VK_UP: to = at - 1; break;
            case VK_DOWN: to = at + 1; break;
            case VK_PRIOR: to = at - page; break;
            case VK_NEXT: to = at + page; break;
            case VK_HOME: to = 0; break;
            case VK_END: to = n - 1; break;
            default: return false;
        }
        if (n > 0) select(std::clamp(to, 0, n - 1));
        return true;
    }

private:
    // height of a tile with its gap; space above the first and below the last
    static constexpr float kTile = 62, kMargin = 6;
    static constexpr float kGraphWidth = 66, kWideEnoughForGraph = 230;

    void select(int i) {
        // (A copy of the device: the entries are replaced by what this leads to.)
        if (i >= 0 && i < itemCount() && onSelect) onSelect(Device(entries_[(size_t)i].device));
    }
    Rect tileRect(int i) const {   // in the window, wherever the list is scrolled to
        return Rect{bounds.x + 8, bounds.y + kMargin - scroll_ + (float)i * kTile, bounds.w - 16, kTile - 4};
    }
    int indexAt(Point p) const {
        if (!bounds.contains(p)) return -1;
        const int i = (int)std::floor((p.y - bounds.y - kMargin + scroll_) / kTile);
        return (i >= 0 && i < itemCount()) ? i : -1;
    }
    int indexOf(const Device& device) const {
        for (int i = 0; i < itemCount(); ++i)
            if (entries_[(size_t)i].device == device) return i;
        return -1;
    }
    // A number that stays with a device while others are plugged in and out. (Only one of `disk` and
    // `adapter` is used, and nothing is in the highest byte of either.)
    static u64 keyOf(const Device& device) {
        return (static_cast<u64>(device.type) << 56) ^ device.adapter ^ device.disk;
    }
    void clampScroll() {
        scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, (float)entries_.size() * kTile + 2 * kMargin - bounds.h));
    }

    std::vector<Entry> entries_;
    Device current_;
    int hot_ = -1;
    float scroll_ = 0;
};

void DeviceList::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.plane);
    c.vline(bounds.r() - c.onePx(), bounds.y, bounds.b(), t.hairline);
    c.pushClip(bounds);
    if (entries_.empty())
        c.text(L"No device matches", Rect{bounds.x + 8, bounds.y + kMargin, bounds.w - 16, kTile}, t.text3, Font::Body,
               Align::Center);
    for (int i = 0; i < itemCount(); ++i) {
        const Rect r = tileRect(i);
        if (r.y + kTile < bounds.y || r.y > bounds.b()) continue;
        const DeviceTile& tile = entries_[(size_t)i].tile;
        const bool sel = entries_[(size_t)i].device == current_;
        if (sel)
            c.fillRound(r, 6, t.dark ? Color::hex(0xffffff, 0.075f) : Color::hex(0x000000, 0.06f));
        else if (i == hot_)
            c.fillRound(r, 6, t.hover);
        if (sel) c.fillRound(Rect{r.x, r.y + 14, 3, r.h - 28}, 1.5f, t.accent);
        Window* w = window();
        if (sel && isFocused() && w && w->active()) c.strokeRound(r, 6, t.accent, 1);   // the arrow keys go here

        const float graphW = r.w >= kWideEnoughForGraph ? kGraphWidth : 0.f;
        c.glyph(tile.glyph, Rect{r.x + 8, r.y, 24, r.h}, sel ? t.accent : t.text2, Font::Icon);
        const float textX = r.x + 40, textW = r.w - 40 - (graphW > 0 ? graphW + 14 : 8);
        c.text(tile.title, Rect{textX, r.y + 9, textW, 20}, t.text, Font::BodyBold);
        c.text(tile.detail, Rect{textX, r.y + 29, textW, 18}, t.text2, Font::Small);
        if (tile.history && graphW > 0) {
            const Rect g{r.r() - graphW - 8, r.y + 12, graphW, r.h - 24};
            c.stroke(g.inset(-1, -1), t.hairline, 1);
            drawSparkline(c, g, *tile.history, 60, tile.fullScale, t.series[tile.series]);
        }
    }
    c.popClip();
}

// ---------------------------------------------------------------- the page
class PerformancePage : public Page, public DeviceNavigator {
public:
    explicit PerformancePage(const PageContext& context) : Page(context) {
        const SettingsStore& st = cx_.settings;
        rangeChoice_ = st.get(setting::performanceRange);
        options_.perCore = st.get(setting::performancePerCore);
        options_.kernelTime = st.get(setting::performanceKernel);

        list_ = add<DeviceList>();
        list_->onSelect = [this](const Device& device) {
            show(device);
        };

        range_ = add<Segmented>();
        range_->scriptId = L"performance.range";
        range_->accessName = L"Time shown";
        range_->onChange = [this](int i) {
            if (i < 0 || i >= (int)ranges_.size()) return;
            rangeChoice_ = ranges_[(size_t)i].choice;
            cx_.settings.set(setting::performanceRange, rangeChoice_);
            update();
        };
        cpuMode_ = add<Segmented>();
        cpuMode_->scriptId = L"performance.cpu";
        cpuMode_->accessName = L"Graphs of the processor";
        cpuMode_->options = {{L"Overall", 0, L"One graph for all processors", L"cpu.overall"},
                             {L"Logical processors", 0, L"One graph per logical processor", L"cpu.logical"}};
        cpuMode_->select(options_.perCore ? 1 : 0);
        cpuMode_->onChange = [this](int i) {
            options_.perCore = i == 1;
            cx_.settings.set(setting::performancePerCore, options_.perCore);
            update();
        };
        kernel_ = add<Checkbox>(L"Show kernel time", options_.kernelTime);
        kernel_->scriptId = L"performance.kernel";
        kernel_->onChange = [this](bool on) {
            options_.kernelTime = on;
            cx_.settings.set(setting::performanceKernel, on);
            update();
        };
        cellBar_ = add<ScrollBar>();
        cellBar_->setVisible(false);
        cellBar_->onScroll = [this](double row) {
            scrollCells((int)std::lround(row));
        };
        updateRanges();
    }

    const wchar_t* name() const override { return L"Performance"; }
    wchar_t glyph() const override { return icon::Performance; }
    std::wstring filterPlaceholder() const override { return L"Filter devices"; }
    std::wstring filterText() const override { return filterText_; }
    Widget* defaultFocus() override { return list_; }

    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        if (visible) update();
    }

    void onShown() override { update(); }

    void onTick() override {
        // While Ctrl is held the window keeps new samples from the pages, so that no row moves under
        // the pointer. Nothing moves here, and the graphs go on by themselves: the figures keep up.
        const auto& snap = cx_.samples.latest();
        if (visible && snap && snap->seq != shownSeq_ && cx_.host.listsHeld()) update();
    }

    void onAppearanceChanged() override {   // the graphs hold colours, and the figures were measured
        boundTo_.reset();
        detailsWidth_ = 0;
        if (visible) update();
    }

    void onFilter(const std::wstring& text) override {
        if (text == filterText_) return;
        filterText_ = text;
        filter_ = filterWords(text);
        update();
    }

    void selectDevice(DeviceType type) override {
        if (!filterText_.empty()) {   // the tile of what is shown should be there to be seen
            filterText_.clear();
            filter_.clear();
        }
        if (visible) cx_.host.setSearchText(filterText_);   // (the box belongs to the page that is shown)
        wanted_ = type;
        update();
    }

    void layout() override {
        Rect r = bounds;
        r.takeTop(kToolbarHeight);
        const bool narrow = r.w < kNarrowPage;   // the tiles drop their small graphs
        list_->setBounds(r.takeLeft(narrow ? kNarrowList : kWideList));
        pane_ = r;
        const DeviceType type = current_.type;
        cpuMode_->setVisible(type == DeviceType::Cpu);
        kernel_->setVisible(type == DeviceType::Cpu);
        toolbarFor_ = type;
        layoutToolbar({range_, cpuMode_, kernel_});
        arrangeDetails();
        placeGraphs();
    }

    bool onWheel(const MouseEvent& e, float, float dy) override {
        if (!cellBar_->visible || !graphArea_.contains(e.pos) || dy == 0) return false;
        wheel_ += dy;   // (a touchpad sends fractions of a step)
        const int rows = (int)wheel_;
        wheel_ -= (float)rows;
        if (rows != 0) scrollCells(topCellRow_ - rows);
        return true;
    }

    void paint(Canvas& c) override;

private:
    // Page and pane geometry.
    static constexpr float kNarrowPage = 860, kNarrowList = 212, kWideList = 260;
    static constexpr float kPaneMargin = 20;
    // from the top of the pane to the heading and to the graphs
    static constexpr float kHeadingTop = 14, kGraphsTop = 58;
    // height of the title row above a graph without captions of its own
    static constexpr float kGraphTitle = 20;
    // (between those of the logical processors: see views/perf_cells.h)
    static constexpr float kGraphGap = 12;
    static constexpr float kDetailsGap = 12;   // between the graphs and the figures
    // height the graphs keep however much there is to say under them
    static constexpr float kLeastGraphs = 120;

    struct Shown {   // a graph in use
        Graph* graph = nullptr;
        std::wstring title;
        GraphPlace place = GraphPlace::Main;
        Rect rect;   // title and plot; empty: not on screen
    };
    // Everything the setting-up of the graphs depends on. While it stays the same there is nothing
    // to set up again: the graphs draw the rings of the history, which grow by themselves.
    struct Binding {
        Device device;
        GraphOptions options;
        int range = 0;
        float interval = 0;
        size_t cores = 0;                // graphs per logical processor appear with the first sample that has them
        const Ring* samples = nullptr;   // as do those of a device that has just been plugged in
        std::array<u64, 2> scales{};
        bool operator==(const Binding&) const = default;
    };

    // Brings the page up to date with the latest sample, the settings and the selection.
    void update();
    void collectDevices(const DeviceSource& from);
    void show(const Device& device);
    void updateRanges();
    bool bindGraphs();
    void setUp(Graph* g, const DeviceGraph& spec, const Theme& t) const;
    bool arrangeDetails();
    void placeGraphs();
    bool placeCells(std::vector<Shown*>& cells);   // true: not all of them fit, and the scroll bar is needed
    void scrollCells(int topRow);
    void drawLegend(Canvas& c, const Graph* g, const Rect& titleRect) const;

    // widgets
    DeviceList* list_ = nullptr;
    Segmented* range_ = nullptr;
    Segmented* cpuMode_ = nullptr;
    Checkbox* kernel_ = nullptr;
    ScrollBar* cellBar_ = nullptr;
    std::vector<Graph*> graphs_;   // all graphs made so far; the first shown_.size() are in use

    // what is selected
    Device chosen_;                      // by the user: found again when it was gone for a while
    Device current_;                     // what the page shows: chosen_, or the processor while that is not there
    std::optional<DeviceType> wanted_;   // asked for by selectDevice() and not yet looked for in a sample
    std::wstring filterText_;
    std::vector<FilterWord> filter_;
    GraphOptions options_;
    int rangeChoice_ = 0;
    float interval_ = 1;              // seconds between two values of the history
    std::vector<TimeRange> ranges_;   // what is offered at this update speed

    // what is on show
    u64 shownSeq_ = 0;   // the sample the texts are from
    std::optional<Binding> boundTo_;
    std::vector<Shown> shown_;
    DeviceHeading heading_;
    DetailsPanel details_;
    float detailsHeight_ = 0;                   // kept free for the details of...
    Device detailsFor_;                         // ...this device...
    float detailsWidth_ = 0;                    // ...in a pane this wide
    DeviceType toolbarFor_ = DeviceType::Cpu;   // the kind of device the toolbar was laid out for
    int topCellRow_ = 0, cellRows_ = 0, cellRowsVisible_ = 0;
    float wheel_ = 0;   // wheel movement over the cells that did not make a whole row yet
    Rect pane_, graphArea_;
};

void PerformancePage::show(const Device& device) {
    chosen_ = device;
    wanted_.reset();
    topCellRow_ = 0;
    update();
    list_->reveal(current_);
}

void PerformancePage::update() {
    const auto snap = cx_.samples.latest();
    if (!snap || !window()) return;
    shownSeq_ = snap->seq;
    const DeviceSource from(*snap, cx_.series);
    updateRanges();
    collectDevices(from);
    heading_ = deviceKind(current_.type).heading(from, current_);
    const bool rebound = bindGraphs();
    if (current_.type != toolbarFor_) {
        layout();
    } else {
        const bool resized = arrangeDetails();
        if (rebound || resized) placeGraphs();
    }
    invalidate();
}

void PerformancePage::collectDevices(const DeviceSource& from) {
    const std::vector<Device> all = listDevices(from.stats);
    const std::optional<DeviceType> wanted = std::exchange(wanted_, std::nullopt);
    if (wanted) {
        const auto first = std::find_if(all.begin(), all.end(), [&](const Device& d) { return d.type == *wanted; });
        if (first != all.end()) chosen_ = *first;
    }
    current_ = Device{};
    std::vector<DeviceList::Entry> items;
    items.reserve(all.size());
    for (const Device& d : all) {
        if (d == chosen_) current_ = d;
        DeviceTile tile = deviceKind(d.type).tile(from, d);
        const bool listed = std::all_of(filter_.begin(), filter_.end(), [&](const FilterWord& word) {
            return (containsI(tile.title, word.text) || containsI(tile.detail, word.text) ||
                    containsI(deviceKind(d.type).heading(from, d).model, word.text)) != word.exclude;
        });
        if (listed) items.push_back({d, std::move(tile)});
    }
    list_->setItems(std::move(items), current_);
    if (wanted) list_->reveal(current_);
}

// The ranges on offer follow from how far back the history reaches at this update speed. The history
// says itself how far apart its values are: it keeps them evenly spaced through pauses and changes
// of speed.
void PerformancePage::updateRanges() {
    const float interval = (float)cx_.series.secondsPerSlot();
    if (!ranges_.empty() && interval == interval_) {
        range_->select(timeRangeIndex(ranges_, rangeChoice_));
        return;
    }
    interval_ = interval;
    ranges_ = timeRanges(interval_, PerfSeries::kCap);
    range_->options = timeRangeOptions(ranges_);
    range_->select(timeRangeIndex(ranges_, rangeChoice_));
    if (window()) layoutToolbar({range_, cpuMode_, kernel_});   // captions of another width
}

void PerformancePage::setUp(Graph* g, const DeviceGraph& spec, const Theme& t) const {
    g->series.clear();
    for (const DeviceGraph::Line& line : spec.lines)
        g->series.push_back(GraphSeries{line.data ? cx_.series.share(*line.data) : nullptr, t.series[line.series],
                                        line.name, line.fill, 1.f});
    g->span = timeRangeSamples(ranges_[(size_t)range_->selected], interval_, PerfSeries::kCap);
    g->intervalSec = interval_;
    g->fixedMax = spec.fullScale;
    g->minAutoMax = spec.leastScale;
    g->niceBase = spec.unitBase;
    g->showLabels = spec.labels;
    g->maxLabelOverride = spec.topLabel;
    if (spec.format)
        g->formatValue = spec.format;
    else
        g->formatValue = [](float v) {
            return fmtPercent(v, 0);
        };
}

// Sets the graphs up for the device shown. False: they already are.
bool PerformancePage::bindGraphs() {
    const auto snap = cx_.samples.latest();
    Window* w = window();
    if (!snap || !w) return false;
    const DeviceSource from(*snap, cx_.series);
    const DeviceKind& kind = deviceKind(current_.type);
    const Binding wanted{current_,
                         options_,
                         range_->selected,
                         interval_,
                         cx_.series.cores.size(),
                         kind.tile(from, current_).history,
                         kind.graphScales(from, current_)};
    if (boundTo_ == wanted) return false;
    boundTo_ = wanted;
    const std::vector<DeviceGraph> specs = kind.graphs(from, current_, options_);
    while (graphs_.size() < specs.size())
        graphs_.push_back(add<Graph>());
    shown_.clear();
    shown_.reserve(specs.size());
    for (size_t i = 0; i < specs.size(); ++i) {
        setUp(graphs_[i], specs[i], w->theme());
        graphs_[i]->accessName = specs[i].title;   // (which this page draws above the graph)
        shown_.push_back(Shown{graphs_[i], specs[i].title, specs[i].place, Rect{}});
    }
    for (size_t i = specs.size(); i < graphs_.size(); ++i) {
        graphs_[i]->setVisible(false);
        graphs_[i]->series.clear();
    }
    return true;
}

// Places the figures for the width of the pane. True: they need another height than before. For one
// device in one width the height only grows, so that a figure that wraps in one sample and not in
// the next does not make the graphs jump.
bool PerformancePage::arrangeDetails() {
    const auto snap = cx_.samples.latest();
    Window* w = window();
    if (!snap || !w || pane_.empty()) return false;
    const DeviceKind& kind = deviceKind(current_.type);
    const float width = std::max(0.f, pane_.w - 2 * kPaneMargin);
    const float needed =
        std::ceil(details_.arrange(w->canvas(), kind.details(DeviceSource(*snap, cx_.series), current_), width)) + 8;
    float height = std::max(needed, kind.usualDetailsHeight());
    if (detailsFor_ == current_ && detailsWidth_ == width) height = std::max(height, detailsHeight_);
    detailsFor_ = current_;
    detailsWidth_ = width;
    return std::exchange(detailsHeight_, height) != height;
}

// Gives every graph in use its place in the right-hand pane.
void PerformancePage::placeGraphs() {
    bool scrolled = false;
    for (Shown& s : shown_)
        s.rect = Rect{};
    if (!pane_.empty()) {
        graphArea_ = pane_.inset(kPaneMargin, kGraphsTop, kPaneMargin, 0);
        graphArea_.h = std::max(kLeastGraphs, graphArea_.h - detailsHeight_ - kDetailsGap);
        std::vector<Shown*> cells;
        // Bands from top to bottom, with their shares of the height; the graphs of a band stand side by side.
        struct Band {
            GraphPlace place;
            float share;
            std::vector<Shown*> graphs;
        } bands[] = {{GraphPlace::Main, 1.f, {}},
                     {GraphPlace::Below, 0.72f, {}},
                     {GraphPlace::Engines, 0.72f, {}},
                     {GraphPlace::Memory, 1.05f, {}}};
        for (Shown& s : shown_) {
            if (s.place == GraphPlace::Cells) cells.push_back(&s);
            for (Band& b : bands)
                if (b.place == s.place) b.graphs.push_back(&s);
        }
        float shares = 0;
        int used = 0;
        for (const Band& b : bands) {
            if (b.graphs.empty()) continue;
            shares += b.share;
            ++used;
        }
        const float height = graphArea_.h - kGraphGap * (float)std::max(0, used - 1);
        float y = graphArea_.y;
        for (Band& b : bands) {
            if (b.graphs.empty()) continue;
            const float h = std::floor(height * b.share / shares), n = (float)b.graphs.size(),
                        w = (graphArea_.w - kGraphGap * (n - 1)) / n;
            float x = graphArea_.x;
            for (Shown* s : b.graphs) {
                s->rect = Rect{x, y, w, h};
                x += w + kGraphGap;
            }
            y += h + kGraphGap;
        }
        if (!cells.empty()) scrolled = placeCells(cells);
    }
    cellBar_->setVisible(scrolled);   // (once, when it is known: hiding it lets go of a mouse that is dragging it)
    for (Shown& s : shown_) {
        s.graph->setVisible(!s.rect.empty());
        // Labelled graphs share their top caption row with the title; bare ones get a title row above.
        s.graph->setBounds(s.graph->showLabels ? s.rect : s.rect.inset(0, kGraphTitle, 0, 0));
    }
}

bool PerformancePage::placeCells(std::vector<Shown*>& cells) {
    const CellGrid grid = arrangeCells(graphArea_, (int)cells.size(), topCellRow_);
    for (size_t i = 0; i < cells.size(); ++i)
        cells[i]->rect = grid.cells[i];
    cellRows_ = grid.rows;
    cellRowsVisible_ = grid.rowsShown;
    topCellRow_ = grid.topRow;
    cellBar_->setRange(cellRows_, cellRowsVisible_, topCellRow_);   // (counted in rows)
    cellBar_->setBounds(grid.scrollBar);
    return grid.scrolled;
}

void PerformancePage::scrollCells(int topRow) {
    topRow = std::clamp(topRow, 0, std::max(0, cellRows_ - cellRowsVisible_));
    if (topRow == topCellRow_) return;
    topCellRow_ = topRow;
    placeGraphs();
    invalidate();
}

// ---------------------------------------------------------------- drawing
void PerformancePage::drawLegend(Canvas& c, const Graph* g, const Rect& titleRect) const {
    // Series key drawn right after the graph title (two or more series only).
    if (g->series.size() < 2) return;
    const Theme& t = c.theme();
    float x = titleRect.x;
    for (const GraphSeries& s : g->series) {
        c.fillRound(Rect{x, titleRect.cy() - 4, 8, 8}, 2, s.color);
        x += 14;
        const float w = c.textWidth(s.name, Font::Small);
        c.text(s.name, Rect{x, titleRect.y, w + 2, titleRect.h}, t.text2, Font::Small);
        x += w + 16;
    }
}

void PerformancePage::paint(Canvas& c) {
    const Theme& t = c.theme();
    paintToolbarBackground(c);
    c.fill(pane_, t.surface);
    if (boundTo_ && !pane_.empty()) {
        const Rect head = pane_.inset(kPaneMargin, kHeadingTop, kPaneMargin, 0);
        const float nameW = c.textWidth(heading_.name, Font::Title);
        c.text(heading_.name, Rect{head.x, head.y, nameW + 4, 30}, t.text, Font::Title);
        c.text(heading_.model, Rect{head.x + nameW + 20, head.y + 2, std::max(0.f, head.w - nameW - 20), 30}, t.text2,
               Font::Subtitle, Align::Right);

        for (const Shown& s : shown_) {
            if (s.rect.empty()) continue;
            const Rect title{s.rect.x, s.rect.y, s.rect.w, 17};
            std::wstring label = s.title;
            if (!s.graph->showLabels && !s.graph->series.empty() && s.graph->series[0].data)
                label += L"   " + fmtPercent(s.graph->series[0].data->back(), 0);
            const float labelW = c.textWidth(label, Font::Small);
            c.text(label, Rect{title.x, title.y, std::min(labelW + 2, title.w), title.h}, t.text2, Font::Small);
            drawLegend(c, s.graph, Rect{title.x + labelW + 18, title.y, std::max(0.f, title.w - labelW - 18), title.h});
        }
        const Point details{pane_.x + kPaneMargin, graphArea_.b() + kDetailsGap + 2};
        c.pushClip(Rect{pane_.x, details.y - 2, pane_.w, std::max(0.f, pane_.b() - details.y + 2)});
        details_.paint(c, details);
        c.popClip();
    }
    paintChildren(c);
    c.hline(bounds.x, bounds.r(), bounds.y + kToolbarHeight - c.onePx(), t.hairline);
}

}   // namespace

std::unique_ptr<Page> makePerformancePage(const PageContext& cx, DeviceNavigator*& devices) {
    auto page = std::make_unique<PerformancePage>(cx);
    devices = page.get();
    return page;
}

}   // namespace app
