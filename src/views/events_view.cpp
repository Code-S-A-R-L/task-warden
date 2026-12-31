// Events page: live file, registry, network, process, image and disk activity (Process Monitor),
// captured through kernel event tracing. Filterable, exportable, bounded in memory: the events and
// every text they mention are kept by the event store (event_store.h), which lets the oldest go.
#include "core/etw.h"
#include "core/event_filter.h"
#include "core/event_store.h"
#include "core/hardening.h"
#include "core/history.h"
#include "core/resilience.h"
#include "ui/table.h"
#include "views/events_banner.h"
#include "views/events_owner.h"
#include "views/grid_util.h"
#include "views/page_parts.h"
#include "views/pages.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

enum class EvCol : int { Time, Process, Pid, Operation, Path, Result, Detail, Duration, Tid };

// up to this many events are filtered between two frames; more, on another thread
constexpr size_t kFilterAtOnce = 20'000;
constexpr size_t kClearWithoutAsking = 100;   // a capture larger than this is not discarded without a question
// in the event of a process that ended: its exit status could not be read
constexpr u64 kExitUnknown = ~0ull;

// Results that mean something is wrong rather than merely not there.
constexpr u32 kStatusAccessDenied = 0xC0000022, kStatusSharingViolation = 0xC0000043, kStatusDiskFull = 0xC000007F,
              kStatusIoDeviceError = 0xC0000185;
bool isTrouble(u32 status) {
    return status == kStatusAccessDenied || status == kStatusSharingViolation || status == kStatusDiskFull ||
           status == kStatusIoDeviceError;
}

wchar_t classGlyph(EvClass c) {
    switch (c) {
        case EvClass::Process: return icon::Apps;
        case EvClass::Image: return icon::Module;
        case EvClass::File: return icon::Document;
        case EvClass::Registry: return icon::Key;
        case EvClass::Network: return icon::Transfer;
        case EvClass::Disk: return icon::Disk;
        case EvClass::Count: break;
    }
    return 0;
}

std::wstring detailText(const TraceEvent& e) {
    if (e.op == EvOp::ProcessExit && e.a == kExitUnknown) return {};
    return EventTracer::detail(e);
}

std::wstring durationText(u32 microseconds) {
    return microseconds >= 1'000'000 ? fmtNumber(microseconds / 1e6, 2) + L" s"
                                     : fmtNumber(microseconds / 1000.0, 3) + L" ms";
}

std::wstring propertiesText(const EventStore::Found& f) {
    const TraceEvent& e = f.event->e;
    std::wstring text =
        format(L"Time:        %s\nProcess:     %s (PID %u, TID %u)\nOperation:   %s\nPath:        %s\nResult:      "
               L"%s\nDetail:      %s",
               fmtFileTime(e.time, true, true).c_str(), f.process().c_str(), e.pid, e.tid, EventTracer::opName(e.op),
               f.path().c_str(), EventTracer::statusText(e.status).c_str(), detailText(e).c_str());
    if (e.durationUs) text += L"\nDuration:    " + durationText(e.durationUs);
    return text;
}

// The process an event names, if it is still there: the same id, held since before the event, by a
// program of the same name.
const ProcRow* processOf(const Snapshot* s, u32 pid, u64 time, const std::wstring& name) {
    const ProcRow* p = s ? ownerAt(*s, pid, time) : nullptr;
    return p && sameProgramName(name, p->id->name) ? p : nullptr;
}

// ---------------------------------------------------------------- the kernel trace, off the UI thread
// Starting the trace, and changing what it records, can take a while: the names of the files and
// registry keys that are open already are collected first. Only one request is ever under way. It
// goes on until what it has set is what was asked for last, so of several quick clicks the last one
// counts, whatever the timing.
class TraceSwitch {
public:
    explicit TraceSwitch(const PageContext& cx) : cx_(cx), state_(std::make_shared<State>(cx)) {}

    // Records these classes of events; 0 stops recording (the trace itself goes on, for the network
    // and disk figures of each process). `settled` runs on the UI thread with an error message, or nothing.
    void request(u32 classes, const std::shared_ptr<bool>& alive, std::function<void(const std::wstring&)> settled) {
        {
            std::lock_guard lk(state_->mu);
            state_->wanted = classes;
            if (state_->busy) return;
            state_->busy = true;
        }
        try {
            cx_.work.run(
                alive, [st = state_] { return work(*st); },
                [st = state_, settled = std::move(settled)](std::wstring* error) {
                    if (!error) st->over();   // it was given up, or never begun, and so did not say so itself
                    settled(error ? *error : std::wstring(L"What is recorded could not be changed: ") + kNoMeans);
                });
        } catch (const std::bad_alloc&) {
            state_->over();
            throw;
        }
    }
    bool busy() const {
        std::lock_guard lk(state_->mu);
        return state_->busy;
    }

private:
    struct State {
        explicit State(const PageContext& cx)
            : tracer(cx.tracer), startTracing(cx.startTracing), executor(cx.work.executor()) {}
        EventTracer& tracer;
        const std::function<std::wstring()> startTracing;
        const std::shared_ptr<Executor> executor;

        std::mutex mu;   // guards what follows
        u32 wanted = 0;
        bool busy = false;

        void over() {
            std::lock_guard lk(mu);
            busy = false;
        }
    };

    static std::wstring work(State& st) {
        for (;;) {
            u32 classes = 0;
            {
                std::lock_guard lk(st.mu);
                classes = st.wanted;
            }
            std::wstring error = apply(st, classes);
            std::lock_guard lk(st.mu);
            if (st.wanted == classes || st.executor->ending()) {
                st.busy = false;
                return error;
            }
        }
    }

    static std::wstring apply(State& st, u32 classes) {
        if (classes && !st.tracer.running())
            if (std::wstring error = st.startTracing(); !error.empty()) return error;
        return st.tracer.setCapture(classes);
    }

    const PageContext& cx_;
    std::shared_ptr<State> state_;   // shared with the request under way, which may outlive the page
};

// ---------------------------------------------------------------- export (on a background thread)
struct Saved {
    std::wstring error;
    size_t events = 0;
};

// `rows`: the numbers of the events to write, ascending; null: all of them. `by`: says when to give up.
Saved writeEventsCsv(const std::wstring& path, const EventSnapshot& chunks, const std::vector<u64>* rows,
                     const Executor& by) {
    Saved saved;
    ExportFile file;
    if (!file.create(path) || !file.add(L"Time,Process,PID,TID,Operation,Path,Result,Detail,Duration (ms)\r\n")) {
        saved.error = file.error();
        return saved;
    }
    size_t row = 0;
    for (const auto& chunk : chunks) {
        if (by.ending()) {
            saved.error = L"Task Warden is closing: the events were not saved";
            return saved;
        }
        auto write = [&](const StoredEvent& s) {
            const TraceEvent& e = s.e;
            ++saved.events;
            return file.add(historyIsoTime(e.time) + L"," + csvField(chunk->process(s)) +
                            format(L",%u,%u,", e.pid, e.tid) + csvField(EventTracer::opName(e.op)) + L"," +
                            csvField(chunk->path(s)) + L"," + csvField(EventTracer::statusText(e.status)) + L"," +
                            csvField(detailText(e)) + L"," +
                            (e.durationUs ? format(L"%.3f", e.durationUs / 1000.0) : std::wstring()) + L"\r\n");
        };
        bool ok = true;
        if (!rows) {
            for (size_t i = 0; i < chunk->events.size() && ok; ++i)
                ok = write(chunk->events[i]);
        } else {
            for (; row < rows->size() && (*rows)[row] < chunk->end() && ok; ++row)
                if ((*rows)[row] >= chunk->first) ok = write(chunk->events[(size_t)((*rows)[row] - chunk->first)]);
        }
        if (!ok) break;
    }
    if (!file.finish()) saved.error = file.error();
    return saved;
}

// ================================================================ the page
class EventsPage : public Page, public TableModel, public EventReceiver {
public:
    explicit EventsPage(const PageContext& context) : Page(context), tracing_(context) {
        const SettingsStore& st = cx_.settings;
        const int chosen = st.get(setting::eventsClasses);
        classes_ = chosen < 0
                       ? EventTracer::CFile | EventTracer::CRegistry | EventTracer::CNetwork | EventTracer::CProcess
                       : (u32)chosen & EventTracer::CAll;
        autoScroll_ = st.get(setting::eventsAutoScroll);
        limited_ = !cx_.run.elevated;
        buildToolbar();
        banner_ =
            add<ElevationBanner>(cx_.host, L"Without administrator rights only process starts and exits are recorded.");
        buildTable();
        syncButtons();
        // Events that were asked for by a page that is no more (see makePage) are not wanted.
        if (cx_.tracer.running() && cx_.tracer.capture()) requestTracing();
    }

    ~EventsPage() override {
        *alive_ = false;
        filterRun_->fetch_add(1);   // a filter run under way has nobody left to work for
    }

    // The page has been taken out of the window. The kernel trace belongs to the program and goes on;
    // nobody takes the events any more that it queues for this page.
    void onRemoved() override {
        *alive_ = false;
        filterRun_->fetch_add(1);
        if (!std::exchange(capturing_, false) || limited_) return;
        try {
            tracing_.request(0, alive_, [](const std::wstring&) {});
        } catch (const std::bad_alloc&) {   // (a page that is built in place of this one asks again)
        }
    }

    const wchar_t* name() const override { return L"Events"; }
    wchar_t glyph() const override { return icon::Events; }
    std::wstring filterPlaceholder() const override {
        return L"Filter events   (text, pid:1234, op:write, path:\\temp, -exclude)";
    }
    std::wstring filterText() const override { return filterText_; }
    std::wstring filterProblem() const override { return filter_->problem(); }
    Widget* defaultFocus() override { return table_; }

    void onFilter(const std::wstring& text) override {
        if (text == filterText_) return;
        filterText_ = text;
        applyFilter();
    }

    void onTick() override { pump(); }
    bool wantsSnapshotsWhileHidden() const override { return capturing_; }
    void onSnapshot(const std::shared_ptr<const Snapshot>& snap) override {
        if (capturing_ && limited_) sampleProcessEvents(*snap);
        // keep draining while hidden so the queue cannot overflow (while the page is shown, onTick
        // does it)
        if (!visible) pump();
    }
    void onShown() override { pump(); }
    void saveState() override {
        cx_.settings.set(setting::eventsClasses, (int)classes_);
        cx_.settings.set(setting::eventsColumns, table_->saveLayout());
    }

    bool onCommand(const KeyEvent& e) override {
        if (!e.mods.ctrl || e.mods.alt || e.mods.shift) return false;
        switch (e.vk) {
            case 'R': setCapturing(!capturing_); return true;
            case 'S': saveCsv(); return true;
            case VK_DELETE: askClear(); return true;
        }
        return false;
    }

    void layout() override {
        Rect r = bounds;
        r.takeTop(kToolbarHeight);
        std::vector<Widget*> items{captureBtn_, clearBtn_};
        for (auto& [cls, b] : classBtns_)
            items.push_back(b);
        items.push_back(scrollBtn_);
        items.push_back(saveBtn_);
        barEnd_ = layoutToolbar(items);
        if (banner_->visible) banner_->setBounds(r.takeTop(ElevationBanner::kHeight));
        table_->setBounds(r);
    }

    void paint(Canvas& c) override {
        paintToolbarBackground(c);
        paintToolbarSummary(c, *this, barEnd_, summary());
        paintChildren(c);
        c.hline(bounds.x, bounds.r(), bounds.y + kToolbarHeight - c.onePx(), c.theme().hairline);
    }

    // ---------------------------------------------------------------- EventReceiver
    void receive(const std::vector<TraceEvent>& events) override {
        for (const TraceEvent& e : events)
            store_.add(e, L"", nameOf(e));
        listNewEvents();
    }

    // ---------------------------------------------------------------- TableModel
    // A row is an event; its key is the event's number, which is never used for another one.
    int rowCount() const override {
        return (int)(filtered() ? rows_.size() : listedTo_ - std::min(listedTo_, store_.first()));
    }
    u64 rowKey(int row) const override { return numberOf(row); }
    int rowOfKey(u64 key) const override {
        if (!filtered()) return key >= store_.first() && key < listedTo_ ? (int)(key - store_.first()) : -1;
        auto it = std::lower_bound(rows_.begin(), rows_.end(), key);
        return it != rows_.end() && *it == key ? (int)(it - rows_.begin()) : -1;
    }

    void cell(int row, int columnId, TableCell& out) const override {
        const EventStore::Found f = store_.find(numberOf(row));
        if (!f) return;
        const TraceEvent& e = f.event->e;
        Window* w = window();
        const Theme& t = w ? w->theme() : Theme::darkTheme();
        switch ((EvCol)columnId) {
            case EvCol::Time:
                out.text = fmtFileTime(e.time, false, true);
                out.font = Font::Mono;
                break;
            case EvCol::Process:
                out.text = f.process();
                if (const ProcRow* p = processOf(cx_.samples.latest().get(), e.pid, e.time, out.text))
                    out.image = cx_.files.icon(p->id->path, p->id->packageFullName);
                break;
            case EvCol::Pid: out.text = format(L"%u", e.pid); break;
            case EvCol::Operation:
                out.text = EventTracer::opName(e.op);
                out.glyph = classGlyph(e.cls);
                out.glyphColor = t.text3;
                break;
            case EvCol::Path: out.text = f.path(); break;
            case EvCol::Result:
                out.text = EventTracer::statusText(e.status);
                if (e.status == 0)
                    out.dim = true;
                else if (isTrouble(e.status)) {
                    out.hasColor = true;
                    out.color = t.critical;
                }
                break;
            case EvCol::Detail: out.text = detailText(e); break;
            case EvCol::Duration:
                if (e.durationUs) out.text = durationText(e.durationUs);
                break;
            case EvCol::Tid:
                if (e.tid) out.text = format(L"%u", e.tid);
                break;
        }
    }

    void activate(int row) override {
        Window* w = window();
        if (!w || row < 0 || row >= rowCount()) return;
        if (const EventStore::Found f = store_.find(numberOf(row)))
            showMessage(*w, L"Event properties", propertiesText(f));
    }

    // Every item works on what the event was when the menu opened: recording goes on meanwhile, and
    // the row can by then be another event.
    void contextMenu(int row, int, Point pos) override {
        Window* w = window();
        if (!w) return;
        Menu m;
        const EventStore::Found f = row >= 0 && row < rowCount() ? store_.find(numberOf(row)) : EventStore::Found{};
        if (f) {
            const TraceEvent e = f.event->e;
            const std::wstring path = f.path(), proc = f.process(), op = EventTracer::opName(e.op);
            const u32 pid = e.pid;
            m.add(L"Properties", [w, text = propertiesText(f)] {
                 showMessage(*w, L"Event properties", text);
             }).makeDefault();
            m.add(L"Go to process", [this, pid, proc, time = e.time] {
                 goToProcess(pid, time, proc);
             }).enable(processOf(cx_.samples.latest().get(), pid, e.time, proc) != nullptr);
            m.sep();
            m.add(format(L"Show only %s (PID %u)", proc.c_str(), pid),
                  [this, pid] { appendFilter(format(L"pid:%u", pid)); });
            m.add(format(L"Hide %s (PID %u)", proc.c_str(), pid),
                  [this, pid] { appendFilter(format(L"-pid:%u", pid)); });
            m.add(L"Show only this path", [this, path] {
                 appendFilter(filterWord(L"path", path, false));
             }).enable(!path.empty());
            m.add(L"Hide this path", [this, path] {
                 appendFilter(filterWord(L"path", path, true));
             }).enable(!path.empty());
            m.add(format(L"Hide %s operations", op.c_str()), [this, op] { appendFilter(filterWord(L"op", op, true)); });
            m.sep();
            if (e.cls == EvClass::File || e.cls == EvClass::Image || e.cls == EvClass::Disk)
                m.add(L"Open file location", [this, path] {
                     cx_.host.shellAction([path] { return openFileLocation(path); });
                 }).enable(path.size() > 2 && path[1] == L':');
            m.add(L"Copy path", [this, path] { copyText(cx_, path, L"path"); }).enable(!path.empty());
            m.add(L"Copy rows\tCtrl+C", [this] { table_->copySelection(); });
            m.sep();
        }
        m.add(capturing_ ? L"Pause\tCtrl+R" : L"Capture\tCtrl+R", [this] { setCapturing(!capturing_); });
        m.add(L"Clear\tCtrl+Del", [this] { askClear(); }).enable(!store_.empty());
        m.add(L"Save as CSV\u2026\tCtrl+S", [this] { saveCsv(); }).enable(rowCount() > 0 && !saving_);
        popupWhileAlive(alive_, m, *w, pos);
    }

    bool charTyped(wchar_t ch) override { return typeToFilter(cx_, ch); }

private:
    // ---------------------------------------------------------------- construction
    void buildToolbar() {
        captureBtn_ = add<Button>(L"Capture", icon::Play, Button::Style::Accent);
        captureBtn_->scriptId = L"events.capture";
        captureBtn_->tip = L"Start or stop capturing events  (Ctrl+R)";
        captureBtn_->onClick = [this] {
            setCapturing(!capturing_);
        };
        clearBtn_ = add<Button>(L"Clear", icon::Delete, Button::Style::Standard);
        clearBtn_->scriptId = L"events.clear";
        clearBtn_->tip = L"Discard all captured events  (Ctrl+Del)";
        clearBtn_->onClick = [this] {
            askClear();
        };
        static constexpr struct {
            const wchar_t* name;
            EvClass cls;
            const wchar_t* tip;
        } kClasses[] = {{L"File", EvClass::File, L"File system activity"},
                        {L"Registry", EvClass::Registry, L"Registry activity"},
                        {L"Network", EvClass::Network, L"TCP and UDP activity"},
                        {L"Process", EvClass::Process, L"Process start and exit"},
                        {L"Image", EvClass::Image, L"DLL and executable image loads"},
                        {L"Disk", EvClass::Disk, L"Physical disk reads and writes"}};
        for (const auto& def : kClasses) {
            Button* b = add<Button>(def.name, classGlyph(def.cls), Button::Style::Standard);
            b->scriptId = L"events." + toLower(def.name);
            b->tip = def.tip;
            b->onClick = [this, cls = def.cls] {
                toggleClass(cls);
            };
            classBtns_.push_back({def.cls, b});
        }
        scrollBtn_ = add<Button>(L"", icon::ChevronDown, Button::Style::Subtle);
        scrollBtn_->scriptId = L"events.follow";
        scrollBtn_->tip = L"Follow new events (auto-scroll)";
        scrollBtn_->onClick = [this] {
            autoScroll_ = !autoScroll_;
            cx_.settings.set(setting::eventsAutoScroll, autoScroll_);
            syncButtons();
            if (autoScroll_) table_->scrollToBottom();
        };
        saveBtn_ = add<Button>(L"", icon::Save, Button::Style::Subtle);
        saveBtn_->scriptId = L"events.save";
        saveBtn_->tip = L"Save the listed events as CSV  (Ctrl+S)";
        saveBtn_->onClick = [this] {
            saveCsv();
        };
    }

    void buildTable() {
        table_ = add<Table>();
        table_->scriptId = L"events.table";
        table_->accessName = L"Events";
        auto col = [](EvCol id, const wchar_t* title, float width, Align align = Align::Left) {
            TableColumn c = gridColumn((int)id, title, width, align);
            c.sortable = false;   // the list is a chronological log
            return c;
        };
        table_->setColumns({col(EvCol::Time, L"Time", 104), col(EvCol::Process, L"Process", 170),
                            col(EvCol::Pid, L"PID", 62, Align::Right), col(EvCol::Operation, L"Operation", 150),
                            col(EvCol::Path, L"Path", 520), col(EvCol::Result, L"Result", 140),
                            col(EvCol::Detail, L"Detail", 300), col(EvCol::Duration, L"Duration", 84, Align::Right),
                            col(EvCol::Tid, L"TID", 62, Align::Right)});
        table_->flexColumnId = (int)EvCol::Path;
        table_->typeAhead = false;
        table_->setRowHeight(22);
        table_->autoScroll = autoScroll_;
        if (const std::wstring saved = cx_.settings.get(setting::eventsColumns); !saved.empty())
            table_->loadLayout(saved);
        table_->sortColumn = -1;
        table_->onLayoutChanged = [this] {
            cx_.settings.set(setting::eventsColumns, table_->saveLayout());
        };
        table_->setModel(this);
    }

    // ---------------------------------------------------------------- what is listed
    // Without a filter the list is the store itself. With one it is `rows_`: the numbers of the
    // events that pass it, ascending, kept up to date as events come and go. Either way it ends
    // before the event with the number `listedTo_`.
    bool filtered() const { return !filter_->empty(); }
    u64 numberOf(int row) const { return filtered() ? rows_[(size_t)row] : store_.first() + (u64)row; }

    // While Ctrl is held the lists stand still, so that the row under the pointer stays there.
    // Recording goes on, and what has been recorded is listed when the key is let go of (onTick).
    bool held() const { return visible && cx_.host.listsHeld(); }

    void listChanged() {
        table_->dataChanged();
        invalidate();
    }

    // Lists the events recorded since the last time.
    void listNewEvents() {
        if (listedTo_ == store_.next()) return;
        if (held()) {
            invalidate();   // (the count in the toolbar goes on)
            return;
        }
        if (filtered()) selectFrom(*filter_, listedTo_, rows_);
        listedTo_ = store_.next();
        listChanged();
    }

    void selectFrom(const EventFilter& filter, u64 from, std::vector<u64>& rows) const {
        for (const auto& chunk : store_.chunks())
            if (chunk->end() > from) filter.select(*chunk, from, rows);
    }

    void dropRowsOfGoneEvents(std::vector<u64>& rows) const {
        rows.erase(rows.begin(), std::lower_bound(rows.begin(), rows.end(), store_.first()));
    }

    // Makes the text in the filter box the filter. A large capture is gone through on another
    // thread, with the old list on show until the new one is there. Typing on while it runs makes
    // it give up, and it is started again for what the box then says.
    void applyFilter() {
        auto wanted = std::make_shared<const EventFilter>(filterText_);
        filterRun_->fetch_add(1);
        wanted_ = nullptr;
        if (wanted->empty() || store_.size() <= kFilterAtOnce) {
            std::vector<u64> rows;
            if (!wanted->empty()) selectFrom(*wanted, store_.first(), rows);
            show(std::move(wanted), std::move(rows));
            return;
        }
        wanted_ = std::move(wanted);
        if (!filtering_) startFilterRun();   // (else the run under way starts it when it has given up)
        invalidate();
    }

    void startFilterRun() {
        struct Selection {
            std::vector<u64> rows;
            u64 upTo = 0;   // the first event that had not been recorded yet
        };
        const u32 run = filterRun_->load();
        auto work = [chunks = store_.snapshot(), upTo = store_.next(), filter = wanted_, newest = filterRun_, run,
                     by = cx_.work.executor()] {
            Selection s;
            s.upTo = upTo;
            for (const auto& chunk : chunks) {
                if (newest->load() != run || by->ending()) break;   // (the result is not used then)
                filter->select(*chunk, 0, s.rows);
            }
            return s;
        };
        cx_.work.run(alive_, std::move(work), [this, run, filter = wanted_](Selection* s) {
            filtering_ = false;
            if (filterRun_->load() != run) {   // something else has been asked for since
                if (wanted_) startFilterRun();
                return;
            }
            wanted_ = nullptr;
            if (!s) {
                if (Window* w = window()) w->toast(std::wstring(L"The filter could not be applied: ") + kNoMeans, true);
                return;
            }
            // Meanwhile the oldest events may have gone, and new ones have come.
            dropRowsOfGoneEvents(s->rows);
            selectFrom(*filter, std::max(s->upTo, store_.first()), s->rows);
            show(filter, std::move(s->rows));
        });
        filtering_ = true;
    }

    // `rows`: what passes the filter of everything recorded so far.
    void show(std::shared_ptr<const EventFilter> filter, std::vector<u64> rows) {
        filter_ = std::move(filter);
        rows_ = std::move(rows);
        listedTo_ = store_.next();
        listChanged();
    }

    void appendFilter(const std::wstring& word) {
        const std::wstring text = filterText_.empty() ? word : filterText_ + L" " + word;
        cx_.host.setSearchText(text);
        onFilter(text);
    }

    // ---------------------------------------------------------------- recording
    // The name of the process an event belongs to: as the kernel trace knows it, else as the sampler
    // does - if the process that has the id now had it already when the event happened.
    std::wstring nameOf(const TraceEvent& e) const {
        std::wstring name = systemProcessName(e.pid);
        if (name.empty()) name = cx_.tracer.processName(e.pid, e.time);
        if (const auto& snap = cx_.samples.latest(); name.empty() && snap)
            if (const ProcRow* p = ownerAt(*snap, e.pid, e.time)) name = p->id->name;
        return name.empty() ? std::wstring(L"Unknown process") : name;
    }

    // Takes over what the kernel trace has queued. The texts are copied out of the tracer as well:
    // it forgets them when it needs the room.
    void addTraced(const std::vector<TraceEvent>& batch) {
        std::unordered_map<u32, std::wstring> names, paths;   // by process id, by the tracer's number
        size_t i = 0;
        try {
            for (; i < batch.size(); ++i) {
                const TraceEvent& e = batch[i];
                auto name = names.find(e.pid);
                if (name == names.end()) name = names.emplace(e.pid, nameOf(e)).first;
                auto path = paths.find(e.path);
                if (path == paths.end())
                    path = paths.emplace(e.path, e.path ? cx_.tracer.text(e.path) : std::wstring()).first;
                store_.add(e, path->second, name->second);
            }
        } catch (const std::bad_alloc&) {   // Windows is out of memory: the rest of the batch counts as dropped
            unrecorded_ += batch.size() - i;
        }
        lostByTrace_ = cx_.tracer.eventsLost();
    }

    // Without the kernel trace, process starts and exits are worked out from consecutive samples.
    void sampleProcessEvents(const Snapshot& s) {
        if (!((classes_ >> (int)EvClass::Process) & 1)) return;
        struct Seen {
            TraceEvent e;
            const std::wstring *path, *name;
        };
        std::vector<Seen> seen;
        // A process is noted down during the sampler's round, a little after the time the sample
        // carries. So a new process still looks new in the sample after that, and only there: what
        // looked new last time is not reported again.
        std::unordered_set<u64> looksNew;
        for (const ProcRow& p : s.procs) {
            const ProcIdentity& id = *p.id;
            if (id.firstSeen <= 0 || id.firstSeen < sampledSince_ || (p.flags & PF_Pseudo)) continue;
            looksNew.insert(p.key());
            if (lookedNew_.count(p.key())) continue;
            TraceEvent e;
            e.time = id.createTime ? id.createTime : s.time;
            e.pid = id.pid;
            e.cls = EvClass::Process;
            e.op = EvOp::ProcessStart;
            e.status = 0;
            e.a = id.ppid;
            seen.push_back(Seen{e,
                                !id.commandLine.empty() ? &id.commandLine
                                : !id.path.empty()      ? &id.path
                                                        : &id.name,
                                &id.name});
        }
        lookedNew_.swap(looksNew);
        for (const ProcRow& p : s.exited) {
            if (p.flags & PF_Pseudo) continue;
            const ProcIdentity& id = *p.id;
            TraceEvent e;
            e.time = s.time;
            e.pid = id.pid;
            e.cls = EvClass::Process;
            e.op = EvOp::ProcessExit;
            e.status = 0;
            e.a = p.hasExitCode ? p.exitCode : kExitUnknown;
            seen.push_back(Seen{e, id.path.empty() ? &id.name : &id.path, &id.name});
        }
        sampledSince_ = s.monotonic;
        if (seen.empty()) return;
        std::stable_sort(seen.begin(), seen.end(), [](const Seen& x, const Seen& y) { return x.e.time < y.e.time; });
        size_t i = 0;
        try {
            for (; i < seen.size(); ++i)
                store_.add(seen[i].e, *seen[i].path, *seen[i].name);
        } catch (const std::bad_alloc&) {
            unrecorded_ += seen.size() - i;
        }
        listNewEvents();
        keepWithinLimit();
    }

    void pump() {
        if (cx_.tracer.running()) {
            incoming_.clear();
            const bool any = cx_.tracer.drain(incoming_) != 0;
            // otherwise the trace runs for the per-process figures only
            if (any && capturing_ && !limited_) addTraced(incoming_);
        } else if (capturing_ && !limited_ && classes_ && !tracing_.busy()) {
            // it ran, and has ended: any administrator's tool can do that
            const std::wstring why = cx_.tracer.lastError();
            tracingSettled(why.empty() ? std::wstring(L"The kernel trace has ended") : why);
        }
        listNewEvents();
        keepWithinLimit();
    }

    // Recorded events take up no more than the machine can spare; the oldest go first.
    void keepWithinLimit() {
        const u64 limit = eventMemoryLimit(), events = store_.bytes(), rows = rows_.size() * sizeof(rows_[0]);
        if (store_.size() <= EventStore::kMaxEvents && events + rows <= limit) return;
        // Letting go of the oldest moves every row up. A list that is held still may go over by a
        // quarter for that long, unless memory has run out.
        if (held() && budget() != Budget::Survival && store_.size() <= EventStore::kMaxEvents / 4 * 5 &&
            events + rows <= limit / 4 * 5)
            return;
        if (budget() == Budget::Survival && capturing_) {
            // Windows is out of memory: recording more would make things worse.
            setCapturing(false);
            if (Window* w = window()) w->toast(L"Event capture stopped: Windows is out of memory", true);
        }
        // The list of rows gets shorter along with the events, so each gives up its share of what is
        // too much. Should that not be enough yet, the next round (four a second) sees to the rest.
        letGo_ += store_.keepWithin(
            events + rows > limit ? (u64)((double)limit * (double)events / (double)(events + rows)) : limit);
        dropRowsOfGoneEvents(rows_);
        if (rows_.capacity() > 2 * rows_.size() + 4096) rows_.shrink_to_fit();
        listChanged();
    }

    void askClear() {
        Window* w = window();
        if (!w || store_.empty()) return;
        if (store_.size() <= kClearWithoutAsking) {
            clear();
            return;
        }
        const std::wstring question = format(L"%s captured events will be discarded. They are saved nowhere else.",
                                             fmtCount(store_.size()).c_str());
        showConfirm(*w, L"Discard the captured events?", question, L"Discard", true,
                    whileAlive(alive_, [this] { clear(); }));
    }

    void clear() {
        store_.clear();
        listedTo_ = store_.next();
        std::vector<u64>().swap(rows_);
        letGo_ = 0;
        table_->clearSelection();
        listChanged();
    }

    // ---------------------------------------------------------------- controls
    void setCapturing(bool on) {
        capturing_ = on;
        limited_ = !cx_.run.elevated;   // with administrator rights the kernel trace is tried, again if need be
        if (limited_)
            sampledSince_ = monotonicSeconds();
        else
            requestTracing();
        syncButtons();
    }

    void requestTracing() {
        tracing_.request(capturing_ ? classes_ : 0, alive_,
                         [this](const std::wstring& error) { tracingSettled(error); });
        invalidate();
    }

    void tracingSettled(const std::wstring& error) {
        if (!error.empty()) {
            if (capturing_ && !cx_.tracer.running()) {
                // No kernel trace to be had (another tool may have taken it): do what works without one.
                limited_ = true;
                sampledSince_ = monotonicSeconds();
                banner_->text = L"No kernel event tracing: only process starts and exits are recorded. " + error;
            }
            if (Window* w = window()) w->toast(error, true);
        } else if (cx_.run.elevated && cx_.tracer.running()) {
            limited_ = false;   // (also when an earlier attempt, whose answer came late, had failed)
        }
        syncButtons();
    }

    void toggleClass(EvClass cls) {
        classes_ ^= 1u << (int)cls;
        cx_.settings.set(setting::eventsClasses, (int)classes_);
        if (capturing_ && !limited_) requestTracing();
        syncButtons();
    }

    void syncButtons() {
        captureBtn_->setText(capturing_ ? L"Pause" : L"Capture");
        captureBtn_->setGlyph(capturing_ ? icon::Pause : icon::Play);
        captureBtn_->setStyle(capturing_ ? Button::Style::Standard : Button::Style::Accent);
        for (auto& [cls, b] : classBtns_) {
            b->setChecked((classes_ >> (int)cls) & 1);
            b->setEnabled(!limited_ || cls == EvClass::Process);   // only process events exist without the kernel trace
        }
        scrollBtn_->setChecked(autoScroll_);
        saveBtn_->setEnabled(!saving_);
        table_->autoScroll = autoScroll_;
        table_->emptyText = capturing_ ? L"Waiting for events\u2026"
                            : limited_ ? L"Press Capture to record process starts and exits"
                                       : L"Press Capture to start recording activity";
        banner_->setVisible(limited_);
        banner_->warning = limited_ && cx_.run.elevated;
        layout();
        invalidate();
    }

    std::wstring summary() const {
        if (!filter_->problem().empty()) return filter_->problem();
        std::wstring s;
        if (tracing_.busy())
            s = L"Preparing\u2026  ";
        else if (store_.empty() && capturing_)
            s = L"Waiting for events\u2026";
        if (wanted_) s += L"Filtering\u2026  ";
        if (!store_.empty()) {
            const std::wstring all = fmtCount(store_.size());
            s += filtered() ? format(L"%s of %s events", fmtCount(rows_.size()).c_str(), all.c_str())
                            : format(L"%s events", all.c_str());
        }
        if (listedTo_ != store_.next()) s += L"   (the list is held while Ctrl is down)";
        if (saving_) s += L"   Saving\u2026";
        if (letGo_) s += format(L"   (the oldest %s let go to limit memory)", fmtCount(letGo_).c_str());
        if (const u64 lost = lostByTrace_ + unrecorded_) s += format(L"   (%s dropped)", fmtCount(lost).c_str());
        return s;
    }

    void goToProcess(u32 pid, u64 time, const std::wstring& name) {
        if (processOf(cx_.samples.latest().get(), pid, time, name))
            cx_.host.goToProcess(pid);
        else
            cx_.host.say(name + L" has exited", true);
    }

    // ---------------------------------------------------------------- export
    void saveCsv() {
        if (!window() || saving_ || rowCount() == 0) return;
        cx_.host.pickSaveFile(SaveAs{L"Save events", datedFileName(L"events", L"csv"), L"CSV files", L"csv"},
                              whileAlive(alive_, [this](const std::wstring& file) { writeCsv(file); }));
    }

    // What is listed at this moment, written on another thread while recording goes on.
    void writeCsv(const std::wstring& file) {
        if (saving_) return;
        auto work = [file, chunks = store_.snapshot(), all = !filtered(), rows = rows_, by = cx_.work.executor()] {
            return writeEventsCsv(file, chunks, all ? nullptr : &rows, *by);
        };
        cx_.work.run(alive_, std::move(work), [this](Saved* saved) {
            saving_ = false;
            syncButtons();
            Window* w = window();
            if (!w) return;
            if (!saved)
                w->toast(std::wstring(L"The events were not saved: ") + kNoMeans, true);
            else if (!saved->error.empty())
                w->toast(saved->error, true);
            else
                w->toast(format(L"Saved %s events", fmtCount(saved->events).c_str()));
        });
        saving_ = true;
        syncButtons();
    }

    Button *captureBtn_ = nullptr, *clearBtn_ = nullptr, *scrollBtn_ = nullptr, *saveBtn_ = nullptr;
    std::vector<std::pair<EvClass, Button*>> classBtns_;
    ElevationBanner* banner_ = nullptr;
    Table* table_ = nullptr;
    float barEnd_ = 0;

    EventStore store_;
    u64 listedTo_ = store_.next();   // the first event that is not listed yet
    std::vector<TraceEvent> incoming_;
    u64 letGo_ = 0;                          // events let go of since the last Clear, to stay within the limit
    u64 lostByTrace_ = 0, unrecorded_ = 0;   // never recorded: lost on the way, or no memory for them

    std::wstring filterText_;
    // what the list on show was made with
    std::shared_ptr<const EventFilter> filter_ = std::make_shared<const EventFilter>();
    std::shared_ptr<const EventFilter> wanted_;   // what a list is being made with; null: nothing is
    std::vector<u64> rows_;                       // see filtered()
    // counts the filters asked for; a run for an earlier one gives up
    std::shared_ptr<std::atomic<u32>> filterRun_ = std::make_shared<std::atomic<u32>>(0u);
    bool filtering_ = false;   // a run is under way

    TraceSwitch tracing_;
    u32 classes_ = 0;
    bool capturing_ = false;
    bool limited_ = false;                // no kernel trace: process starts and exits, from the samples
    double sampledSince_ = 0;             // limited: processes first seen after this moment are new
    std::unordered_set<u64> lookedNew_;   // limited: the processes that looked new in the latest sample

    bool autoScroll_ = true;
    bool saving_ = false;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}   // namespace

std::unique_ptr<Page> makeEventsPage(const PageContext& cx) {
    return std::make_unique<EventsPage>(cx);
}

}   // namespace app
