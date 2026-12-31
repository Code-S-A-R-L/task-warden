// Counters page (Performance Monitor): chart any Windows performance counter over time, up to eight
// at once on a single axis, either in their own units or normalised to each series' peak.
//   counters_engine.h   samples the counters, on a thread of its own
//   counters_series.h   what was sampled of one counter, with the times
//   counters_chart.h    draws it
//   counters_log.h      writes it to a CSV file
//   counters_dialog.h   "Add counters"
#include "core/counters.h"
#include "core/counters_engine.h"
#include "views/counters_chart.h"
#include "views/counters_dialog.h"
#include "views/counters_log.h"
#include "views/list_page.h"
#include "views/pages.h"
#include "views/perf_time_range.h"
#include "views/view_tasks.h"

#include <cmath>

namespace app {

using namespace tw;
using namespace ui;

namespace {

// The columns of the list. The settings file keeps their widths under these numbers: another column gets
// the next free one.
enum class CtrCol : int { Counter, Instance, Object, Last, Average, Minimum, Maximum, Chart };

constexpr int kMaxPlotted = kSeriesCount;   // the categorical palette has eight fixed slots; never cycle it
constexpr size_t kMostCounters = 200;       // in the list; each is asked for at every sample and keeps its history
constexpr size_t kLongestPath = 2048;       // what the performance library takes at most
constexpr u32 kNoValueAfter = 3;            // samples without a value until a new counter is said to have none
constexpr double kStalledSeconds = 5.0;     // a provider that has not answered for this long is named

std::wstring fmtValue(double v) {
    if (std::isnan(v)) return L"";
    const double a = std::abs(v);
    if (a >= 1e7) return fmtCompact(v);
    if (a >= 1000) return (v < 0 ? L"-" : L"") + fmtCount((u64)std::llround(a));
    if (a == 0) return L"0";
    return fmtNumber(v, a >= 100 ? 1 : a >= 1 ? 2 : 3);
}

struct Counter {
    CounterId id = 0;
    CounterPath path;   // its parts are empty until the engine has taken it apart
    std::shared_ptr<CounterSeries> series = std::make_shared<CounterSeries>();
    int slot = -1;                // palette slot when plotted, -1 when hidden
    std::wstring error;           // why it cannot be sampled
    std::wstring silentBecause;   // it is sampled and has brought no value for a while: why

    const std::wstring& name() const { return path.counter.empty() ? path.path : path.counter; }
    std::wstring label() const { return path.instance.empty() ? name() : name() + L" (" + path.instance + L")"; }
};

class CountersPage : public ListPage {
public:
    explicit CountersPage(const PageContext& context)
        : ListPage(context), engine_(engineCallbacks()),
          log_(cx_.work.executor(), CounterLog::Host{[this](const std::wstring& file) { logBegun(file); },
                                                     [this](const std::wstring& error) {
                                                         logFailed(error);
                                                     }}) {
        const SettingsStore& st = cx_.settings;
        rangeIndex_ = st.get(setting::countersRange);
        normalized_ = st.get(setting::countersNormalized);
        buildToolbar();
        chart_ = add<CounterChart>();
        chart_->scriptId = L"counters.chart";
        chart_->accessName = L"Chart";
        chart_->formatValue = fmtValue;
        buildGrid();

        // The engine (and with it the performance-counter library) only starts when this page is
        // first opened; counters added before that are queued. After that it keeps collecting, so
        // the history is continuous while you look at other pages.
        const std::wstring saved = st.get(setting::countersList);
        if (saved == setting::countersList.def) {   // never chosen
            for (const wchar_t* path : {L"\\Processor Information(_Total)\\% Processor Time",
                                        L"\\Memory\\% Committed Bytes In Use", L"\\PhysicalDisk(_Total)\\% Disk Time"})
                addCounter(CounterPath{path});
        } else {
            for (std::wstring& path : split(saved, L'\t'))
                addCounter(CounterPath{std::move(path)});
        }
        showCounters();
        followUpdateSpeed();
    }

    ~CountersPage() override { *alive_ = false; }   // (what the engine and the log still send finds nobody)
    void onRemoved() override {
        ListPage::onRemoved();
        engine_.stop(0);
        log_.stop();
    }

    const wchar_t* name() const override { return L"Counters"; }
    wchar_t glyph() const override { return icon::Counters; }
    std::wstring filterPlaceholder() const override { return L"Filter counters"; }

    void onShown() override {
        engineDown_ = !engine_.start();
        followUpdateSpeed();
        showValues();
    }
    void onTick() override {
        followUpdateSpeed();
        const std::optional<CounterStall> stall = countersNotAnswering(kStalledSeconds);
        const std::wstring stalled = stall ? stall->object : std::wstring();
        if (stalled != stalledObject_) {
            stalledObject_ = stalled;
            invalidate();
        }
        if (stale_ && onScreen()) showValues();
    }
    // The counters are sampled at the program's update speed, and not at all while updates are paused.
    // Whichever of these comes first after a change of speed passes it on.
    bool wantsSnapshotsWhileHidden() const override { return engine_.interval() != updateSpeed(); }
    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        followUpdateSpeed();
        if (stale_ && onScreen()) showValues();
    }
    void onOptionsChanged() override {
        followUpdateSpeed();
        ListPage::onOptionsChanged();
        showCounters();   // (the theme may be another one, and with it the colours of the series)
    }

    void saveState() override {
        std::wstring list;
        for (const auto& c : counters_) {
            if (!list.empty()) list += L'\t';
            list += c->path.path;
        }
        cx_.settings.set(setting::countersList, list);
    }

    void layout() override {
        ListPage::layout();
        Rect r = grid_->bounds;
        const float height = std::clamp(std::floor(r.h * 0.52f), 160.f, std::max(160.f, r.h - 140.f));
        chartArea_ = r.takeTop(height);
        chart_->setBounds(chartArea_.inset(16, 30, 16, 6));
        grid_->setBounds(r);
    }

    void paintBackground(Canvas& c) override { c.fill(chartArea_, c.theme().surface); }

    void paint(Canvas& c) override {
        const Theme& t = c.theme();
        ListPage::paint(c);
        const Rect caption{chartArea_.x + 16, chartArea_.y + 8, chartArea_.w - 32, 20};
        const std::wstring trouble = troubleText();
        c.text(trouble.empty() ? captionText() : trouble, caption, trouble.empty() ? t.text2 : t.warning, Font::Small);
        if (log_.on())
            c.text(L"\u25CF Logging to " + baseName(log_.file()), caption, t.good, Font::Small, Align::Right);
        c.hline(chartArea_.x, chartArea_.r(), chartArea_.b() - c.onePx(), t.hairline);
    }

protected:
    std::wstring summary() const override {
        return counters_.empty() ? std::wstring() : format(L"%zu counters, %d plotted", counters_.size(), plotted());
    }

private:
    // ---------------------------------------------------------------- construction
    // The engine calls these on its own thread, possibly after this page has gone: they carry what
    // they need, and the page is only touched on the window's thread, once it is known to exist.
    CounterEngine::Callbacks engineCallbacks() {
        const std::weak_ptr<bool> token = alive_;
        return CounterEngine::Callbacks{[this, token, executor = cx_.work.executor()](CounterEngine::Sample sample) {
                                            executor->onWindowThread([this, token, sample = std::move(sample)] {
                                                if (auto live = token.lock(); live && *live) applySample(sample);
                                            });
                                        },
                                        [this, token, executor = cx_.work.executor()](CounterEngine::Added added) {
                                            executor->onWindowThread([this, token, added = std::move(added)] {
                                                if (auto live = token.lock(); live && *live) applyAdded(added);
                                            });
                                        }};
    }

    void buildToolbar() {
        Button* addBtn = tool<Button>(L"Add counters", icon::Add, Button::Style::Accent);
        addBtn->scriptId = L"counters.add";
        addBtn->onClick = [this] {
            openDialog();
        };
        presetBtn_ = tool<Button>(L"Presets", (wchar_t)0, Button::Style::Standard);
        presetBtn_->scriptId = L"counters.presets";
        presetBtn_->dropdown = true;
        presetBtn_->onClick = [this] {
            presetMenu();
        };
        Button* removeBtn = tool<Button>(L"", icon::Delete, Button::Style::Subtle);
        removeBtn->scriptId = L"counters.remove";
        removeBtn->tip = L"Remove the selected counters  (Del)";
        removeBtn->onClick = [this] {
            remove(selectedIds());
        };
        Segmented* range = tool<Segmented>();
        range->scriptId = L"counters.range";
        range->accessName = L"Time shown";
        range->options = timeRangeOptions(ranges_);
        range->select(rangeIndex_);
        range->onChange = [this](int i) {
            rangeIndex_ = i;
            cx_.settings.set(setting::countersRange, i);
            syncChart();
        };
        Segmented* scale = tool<Segmented>();
        scale->scriptId = L"counters.scale";
        scale->accessName = L"Scale";
        scale->options = {{L"Own units", 0, L"All series share one axis in the counters' own units", L"scale.own"},
                          {L"Normalised", 0,
                           L"Each series scaled to its own peak, to compare counters with different units",
                           L"scale.normalised"}};
        scale->select(normalized_ ? 1 : 0);
        scale->onChange = [this](int i) {
            normalized_ = i == 1;
            cx_.settings.set(setting::countersNormalized, normalized_);
            syncChart();
        };
        logBtn_ = tool<Button>(L"Log to CSV", icon::Save, Button::Style::Standard);
        logBtn_->scriptId = L"counters.log";
        logBtn_->tip = L"Write every sample to a CSV file";
        logBtn_->onClick = [this] {
            toggleLog();
        };
    }

    void buildGrid() {
        auto col = [](CtrCol id, const wchar_t* title, float width, bool number = false) {
            return gridColumn((int)id, title, width, number ? Align::Right : Align::Left, number);
        };
        grid_->nameList(L"counters.table", L"Counters");
        TableColumn onChart = col(CtrCol::Chart, L"Chart", 70);
        onChart.tip = L"Plotted on the chart  (Space or double-click)";
        grid_->setColumns({col(CtrCol::Counter, L"Counter", 280), onChart, col(CtrCol::Instance, L"Instance", 200),
                           col(CtrCol::Object, L"Object", 200), col(CtrCol::Last, L"Last", 110, true),
                           col(CtrCol::Average, L"Average", 110, true), col(CtrCol::Minimum, L"Minimum", 110, true),
                           col(CtrCol::Maximum, L"Maximum", 110, true)});
        grid_->stretchColumn((int)CtrCol::Counter);
        grid_->keepLayout(setting::countersColumns.name);
        grid_->setEmptyText(L"No counters yet. Use Add counters or a preset to start charting.",
                            L"No counters match the filter");
        grid_->onTooltip = [this](const GridRow& row, int column) {
            const Counter* c = find(row.data);
            return c && column == (int)CtrCol::Last ? (c->error.empty() ? c->silentBecause : c->error) : std::wstring();
        };
        grid_->onContext = [this](const GridRow* row, int, Point pos) {
            menu(row, pos);
        };
        grid_->onActivate = [this](const GridRow& row) {
            togglePlotted(row.data);
        };
        grid_->onKey = [this](const KeyEvent& e) {
            if (e.vk == VK_DELETE) {
                remove(selectedIds());
                return true;
            }
            if (e.vk == VK_SPACE) {
                if (const GridRow* r = grid_->focused()) togglePlotted(r->data);
                return true;
            }
            return false;
        };
    }

    // ---------------------------------------------------------------- the counters (GridRow::data is the CounterId)
    Counter* find(CounterId id) const {
        auto it = byId_.find(id);
        return it == byId_.end() ? nullptr : it->second;
    }

    int plotted() const {
        return (int)std::count_if(counters_.begin(), counters_.end(), [](const auto& c) { return c->slot >= 0; });
    }

    int freeSlot() const {
        bool used[kMaxPlotted] = {};
        for (const auto& c : counters_)
            if (c->slot >= 0) used[c->slot] = true;
        for (int i = 0; i < kMaxPlotted; ++i)
            if (!used[i]) return i;
        return -1;
    }

    // Puts a counter on the list. After one or more of these: showCounters().
    CounterDialog::Added addCounter(const CounterPath& path) {
        using Added = CounterDialog::Added;
        // (from a damaged settings file: left out)
        if (path.path.empty() || path.path.size() > kLongestPath) return Added::AlreadyThere;
        if (paths_.count(toLower(path.path))) return Added::AlreadyThere;
        if (counters_.size() >= kMostCounters) return Added::Full;
        auto c = std::make_unique<Counter>();
        const CounterId id = c->id = nextId_++;
        const std::wstring key = toLower(path.path);
        c->path = path;
        c->slot = freeSlot();   // plotted if a palette slot is free; otherwise it is listed but hidden
        counters_.push_back(std::move(c));
        try {
            byId_[id] = counters_.back().get();
            paths_.insert(key);
            engine_.add(id, path.path);
        } catch (const std::bad_alloc&) {   // all of it or nothing
            byId_.erase(id);
            paths_.erase(key);
            counters_.pop_back();
            throw;
        }
        return Added::Yes;
    }

    void addCounters(const std::vector<CounterPath>& paths) {
        bool full = false;
        for (const CounterPath& p : paths)
            full = addCounter(p) == CounterDialog::Added::Full || full;
        counterListChanged();
        if (Window* w = window(); w && full)
            w->toast(format(L"At most %zu counters can be listed", kMostCounters), true);
    }

    std::vector<CounterId> selectedIds() const {
        std::vector<CounterId> ids;
        for (const GridRow* r : grid_->selected())
            ids.push_back(r->data);
        return ids;
    }

    void remove(const std::vector<CounterId>& ids) {
        for (CounterId id : ids) {
            const Counter* c = find(id);
            if (!c) continue;
            engine_.remove(id);
            paths_.erase(toLower(c->path.path));
            byId_.erase(id);
            counters_.erase(
                std::find_if(counters_.begin(), counters_.end(), [c](const auto& x) { return x.get() == c; }));
        }
        if (!ids.empty()) counterListChanged();
    }

    void removeAll() {
        std::vector<CounterId> ids;
        for (const auto& c : counters_)
            ids.push_back(c->id);
        remove(ids);
    }

    void togglePlotted(CounterId id) {
        Counter* c = find(id);
        if (!c) return;
        if (c->slot >= 0) {
            c->slot = -1;
        } else {
            c->slot = freeSlot();
            if (Window* w = window(); w && c->slot < 0)
                w->toast(format(L"At most %d counters can be plotted at once; hide one first", kMaxPlotted), true);
        }
        showCounters();
    }

    void counterListChanged() {
        showCounters();
        saveState();
    }

    // ---------------------------------------------------------------- what the engine sends
    int updateSpeed() const {
        const int ms = cx_.options.refreshMs;
        return ms > 0 ? std::max(CounterEngine::kFastestMs, ms) : 0;
    }
    void followUpdateSpeed() {
        if (engine_.interval() == updateSpeed()) return;
        engine_.setInterval(updateSpeed());
        invalidate();
    }

    void applyAdded(const CounterEngine::Added& added) {
        Counter* c = find(added.id);
        if (!c) return;
        c->error = added.error;
        if (c->path.counter.empty()) {
            c->path.object = added.object;
            c->path.instance = added.instance;
            c->path.counter = added.counter;
        }
        showCounters();
    }

    void applySample(const CounterEngine::Sample& sample) {
        // After a pause, or when a provider has held the others up for long, a line drawn from the
        // last sample to this one would show values nobody measured. (What is long depends on the
        // slower of the two speeds: that may just have been changed.)
        const double usual = std::max(sample.interval, lastInterval_);
        const bool resumed = chart_->newest > 0 && sample.at - chart_->newest > 3 * usual + 2;
        if (resumed)
            for (const auto& c : counters_)
                if (c->series->size()) c->series->add(chart_->newest, std::numeric_limits<double>::quiet_NaN());
        lastInterval_ = sample.interval;
        measuredInterval_ = resumed ? 0 : sample.measured;
        for (const auto& [id, value] : sample.values) {
            Counter* c = find(id);
            if (!c) continue;
            c->series->add(sample.at, value);
            c->silentBecause.clear();
        }
        for (const auto& [id, why] : sample.silent)
            if (Counter* c = find(id))
                c->silentBecause =
                    why.empty() ? std::wstring(L"It brings no value: what it counts is not there any more") : why;
        chart_->newest = sample.at;
        if (log_.on()) {
            std::vector<CounterLog::Column> columns;
            columns.reserve(counters_.size());
            for (const auto& c : counters_)
                columns.push_back(CounterLog::Column{c->id, c->path.path});
            log_.add(sample, std::move(columns));
        }
        followUpdateSpeed();
        if (onScreen())
            showValues();
        else
            stale_ = true;
    }

    // ---------------------------------------------------------------- showing them
    // The table and the chart are only brought up to date while they can be seen.
    bool onScreen() const {
        const Window* w = window();
        return visible && w && (cx_.run.offScreen || (IsWindowVisible(w->hwnd()) && !IsIconic(w->hwnd())));
    }

    void showValues() {
        stale_ = false;
        rebuildRows();
        invalidate();
    }

    void showCounters() {
        rebuildRows();
        syncChart();
    }

    void syncChart() {
        const Window* w = window();
        const Theme& t = w ? w->theme() : Theme::darkTheme();
        chart_->seconds = ranges_[(size_t)rangeIndex_].seconds;
        chart_->normalized = normalized_;
        chart_->lines.clear();
        for (const auto& c : counters_)
            if (c->slot >= 0) chart_->lines.push_back(CounterChart::Line{c->series, t.series[c->slot], c->label()});
        invalidate();
    }

    static std::wstring lastText(const Counter& c) {
        if (!c.error.empty()) return c.error;
        const double last = c.series->last();
        if (!std::isnan(last)) return fmtValue(last);
        return c.series->any() || c.series->missed() >= kNoValueAfter ? L"no data" : L"";
    }

    void rebuildRows() {
        const Window* w = window();
        const Theme& t = w ? w->theme() : Theme::darkTheme();
        std::vector<GridRow> rows;
        rows.reserve(counters_.size());
        for (const auto& c : counters_) {
            const CounterSeries& s = *c->series;
            GridRow r;
            r.key = c->id;
            r.data = c->id;
            r.glyph = icon::Dot;
            r.glyphColor = c->slot >= 0 ? t.series[c->slot] : t.text3.fade(0.45f);
            r.dim = c->slot < 0;
            setCell(r, CtrCol::Counter, c->name());
            // (the colour of the dot says it to some only)
            setCell(r, CtrCol::Chart, c->slot >= 0 ? L"Plotted" : L"");
            setCell(r, CtrCol::Instance, c->path.instance);
            setCell(r, CtrCol::Object, c->path.object);
            setCell(r, CtrCol::Last, lastText(*c));
            setCell(r, CtrCol::Average, fmtValue(s.average()));
            setCell(r, CtrCol::Minimum, fmtValue(s.least()));
            setCell(r, CtrCol::Maximum, fmtValue(s.most()));
            // (What is not a number sorts as having no value, not as zero.)
            r.num((size_t)CtrCol::Last, s.last());
            r.num((size_t)CtrCol::Average, s.average());
            r.num((size_t)CtrCol::Minimum, s.least());
            r.num((size_t)CtrCol::Maximum, s.most());
            if (!c->error.empty())
                r.style((int)CtrCol::Last).ink = Ink::Critical;
            else if (std::isnan(s.last()))
                r.style((int)CtrCol::Last).ink = Ink::Faint;
            rows.push_back(std::move(r));
        }
        grid_->setRows(std::move(rows));
    }

    std::wstring captionText() const {
        if (!plotted()) return L"Double-click a counter below to plot it";
        std::wstring s =
            normalized_ ? L"Each series as a share of its own peak in the window" : L"Counter values (shared axis)";
        // How often a value is really taken: a slow provider makes it less often than the update speed says.
        if (engine_.interval() == 0)
            s += L"   \u2022   updates are paused";
        else if (measuredInterval_ > 0)
            s += L"   \u2022   a value every " + fmtNumber(measuredInterval_, 1) + L" s";
        return s;
    }

    // Why there may be nothing new to see; empty: all is well.
    std::wstring troubleText() const {
        if (engineDown_) return L"The counters are not sampled: Windows is out of threads.";
        if (!stalledObject_.empty()) return L"Waiting for the performance counters of \"" + stalledObject_ + L"\"";
        return {};
    }

    // ---------------------------------------------------------------- menus
    void openDialog() {
        Window* w = window();
        if (!w) return;
        // (The dialog can outlast this page: see whileAlive.)
        auto add = [this, token = std::weak_ptr<bool>(alive_)](const CounterPath& path) {
            const auto live = token.lock();
            return live && *live ? addCounter(path) : CounterDialog::Added::Full;
        };
        w->pushOverlay(std::make_unique<CounterDialog>(
            cx_,
            CounterDialog::Host{std::move(add), whileAlive(alive_, [this] { counterListChanged(); }), kMostCounters}));
    }

    void presetMenu() {
        Window* w = window();
        if (!w) return;
        auto preset = [this](std::initializer_list<const wchar_t*> paths) {
            std::vector<CounterPath> list;
            for (const wchar_t* path : paths)
                list.push_back(CounterPath{path});
            return [this, list = std::move(list)] {
                addCounters(list);
            };
        };
        Menu m;
        m.add(L"Processor", preset({L"\\Processor Information(_Total)\\% Processor Time",
                                    L"\\Processor Information(_Total)\\% Privileged Time",
                                    L"\\System\\Processor Queue Length", L"\\System\\Context Switches/sec"}));
        m.add(L"Memory", preset({L"\\Memory\\% Committed Bytes In Use", L"\\Memory\\Available MBytes",
                                 L"\\Memory\\Pages/sec", L"\\Memory\\Page Faults/sec"}));
        m.add(
            L"Disk",
            preset({L"\\PhysicalDisk(_Total)\\% Disk Time", L"\\PhysicalDisk(_Total)\\Avg. Disk Queue Length",
                    L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec"}));
        m.add(L"Network (all adapters)", [this] { addNetworkCounters(); });
        m.add(L"System health",
              preset({L"\\Processor Information(_Total)\\% Processor Time", L"\\Memory\\% Committed Bytes In Use",
                      L"\\PhysicalDisk(_Total)\\% Disk Time", L"\\System\\Processor Queue Length"}));
        m.sep();
        m.add(L"Remove all counters", [this] { removeAll(); }).enable(!counters_.empty());
        popupWhileAlive(alive_, m, *w, Point{presetBtn_->bounds.x, presetBtn_->bounds.b() + 2});
    }

    void addNetworkCounters() {
        struct Found {
            std::vector<CounterPath> paths;
            CounterStatus status;
        };
        cx_.work.run(
            alive_,
            [] {
                const std::wstring object = L"Network Interface";
                Found f;
                std::vector<std::wstring> counters, adapters;
                pdhEnumObjectItems(object, counters, adapters, &f.status);
                for (const std::wstring& adapter : adapters) {
                    for (const wchar_t* counter : {L"Bytes Received/sec", L"Bytes Sent/sec"})
                        f.paths.push_back(CounterPath{pdhMakePath(object, adapter, counter), object, adapter, counter});
                }
                return f;
            },
            [this](Found* f) {
                if (f && !f->paths.empty()) {
                    addCounters(f->paths);
                    return;
                }
                Window* w = window();
                if (!w) return;
                if (f && f->status.ok())
                    w->toast(L"There is no network adapter with counters", true);
                else
                    w->toast(L"The network adapters could not be read: " +
                                 (f ? f->status.text() : std::wstring(kNoMeans)),
                             true);
            });
    }

    void menu(const GridRow* row, Point pos) {
        Window* w = window();
        if (!w) return;
        Menu m;
        if (const Counter* c = row ? find(row->data) : nullptr) {
            const CounterId id = c->id;
            const std::wstring path = c->path.path;
            m.add(L"Plot on chart\tSpace", [this, id] { togglePlotted(id); }).check(c->slot >= 0);
            m.add(L"Explain this counter", [this, path] { explain(path); });
            m.add(L"Copy counter path", [this, path] { copyText(cx_, path, L"counter path"); });
            m.add(L"Remove\tDel", [this, ids = selectedIds()] { remove(ids); });   // (those that are selected now)
            m.sep();
        }
        m.add(L"Add counters\u2026", [this] { openDialog(); });
        m.add(L"Remove all counters", [this] { removeAll(); }).enable(!counters_.empty());
        popupWhileAlive(alive_, m, *w, pos);
    }

    void explain(const std::wstring& path) {
        cx_.work.run(
            alive_, [path] { return pdhExplain(path); },
            [this, path](std::wstring* text) {
                Window* w = window();
                if (!w) return;
                constexpr size_t kLongest = 4000;   // (written by whoever installed the counter)
                showMessage(*w, path,
                            text && !text->empty() ? text->substr(0, kLongest)
                                                   : L"Windows provides no description for this counter.");
            });
    }

    // ---------------------------------------------------------------- CSV logging
    void toggleLog() {
        Window* w = window();
        if (!w) return;
        if (log_.on()) {
            log_.stop();
            w->toast(L"Logging stopped");
            syncLogButton();
            return;
        }
        cx_.host.pickSaveFile(SaveAs{L"Log counters", L"counters.csv", L"CSV files", L"csv"},
                              whileAlive(alive_, [this](const std::wstring& file) {
                                  log_.start(file);
                                  syncLogButton();
                              }));
    }

    void logBegun(const std::wstring& file) {
        if (Window* w = window()) w->toast(L"Logging counters to " + file);
        invalidate();
    }

    void logFailed(const std::wstring& error) {
        if (Window* w = window()) w->toast(error, true);
        syncLogButton();
    }

    void syncLogButton() {
        logBtn_->setChecked(log_.on());
        logBtn_->setText(log_.on() ? L"Stop logging" : L"Log to CSV");
        layout();
        invalidate();
    }

    Button *presetBtn_ = nullptr, *logBtn_ = nullptr;
    CounterChart* chart_ = nullptr;
    Rect chartArea_;
    const std::vector<TimeRange> ranges_ = allTimeRanges();
    int rangeIndex_ = 0;   // in ranges_
    bool normalized_ = true;

    std::vector<std::unique_ptr<Counter>> counters_;
    std::unordered_map<CounterId, Counter*> byId_;
    std::unordered_set<std::wstring> paths_;   // of every counter on the list, in lower case
    CounterId nextId_ = 1;

    CounterEngine engine_;
    CounterLog log_;
    double lastInterval_ = 0;       // the engine's, in seconds, when the latest sample was taken
    double measuredInterval_ = 0;   // between the last two samples, as it really was; 0: not known
    bool engineDown_ = false;       // the engine could not be started
    std::wstring stalledObject_;    // the performance object that is not answering
    bool stale_ = false;            // samples have come in that the table does not show yet
};

}   // namespace

std::unique_ptr<Page> makeCountersPage(const PageContext& cx) {
    return std::make_unique<CountersPage>(cx);
}

}   // namespace app
