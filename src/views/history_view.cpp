// History page: every process that started - also the ones that have gone - with what started it.
//   Timeline   the processes, newest first; selecting one shows the chain of who started whom
//   Mothers    programs that start others and leave (or keep launching short-lived ones), with what
//              would start them again and the means to stop that
// The records come from core/history.h, which keeps them whether or not this page is open. The two
// views are in history_timeline.cpp and history_mothers.cpp; this is the page around them: the
// toolbar, which of the two is shown, and the capture from boot.
#include "core/bootcapture.h"
#include "views/events_banner.h"
#include "views/history_actions.h"
#include "views/history_mothers.h"
#include "views/history_timeline.h"
#include "views/page_parts.h"
#include "views/pages.h"
#include "views/view_tasks.h"

namespace app {

using namespace tw;
using namespace ui;

namespace {

class HistoryPage : public Page {
public:
    explicit HistoryPage(const PageContext& context) : Page(context) {
        buildToolbar();
        banner_ = add<ElevationBanner>(cx_.host, L"Without administrator rights, short-lived processes can be missed.");
        banner_->setVisible(!cx_.run.elevated);
        timeline_ = add<HistoryTimeline>(cx_, HistoryTimeline::Host{[this] { syncButtons(); },
                                                                    [this](const std::wstring& text) {
                                                                        setFilterBox(text);
                                                                    }});
        mothers_ = add<HistoryMothers>(cx_, HistoryMothers::Host{[this] { syncButtons(); },
                                                                 [this](const std::wstring& filter) {
                                                                     showTimeline(filter);
                                                                 }});
        mothers_->setVisible(false);
        syncButtons();
    }

    ~HistoryPage() override { *alive_ = false; }
    void onRemoved() override { *alive_ = false; }   // (each of the two views has a token of its own)

    const wchar_t* name() const override { return L"History"; }
    wchar_t glyph() const override { return icon::Clock; }
    std::wstring filterPlaceholder() const override {
        return mothersMode_ ? L"Filter programs"
                            : L"Filter history   (name, PID, command line, user, what started it, signer, hash)";
    }
    std::wstring filterText() const override { return filterText_; }
    Widget* defaultFocus() override { return mothersMode_ ? mothers_->focusTarget() : timeline_->focusTarget(); }

    void onFilter(const std::wstring& text) override {
        if (text == filterText_) return;
        filterText_ = text;
        if (mothersMode_)
            mothers_->setFilter(text);
        else
            timeline_->setFilter(text);
        invalidate();
    }

    void onShown() override {
        refreshBootState();
        timeline_->onShown();
        refresh();
    }

    void onSnapshot(const std::shared_ptr<const Snapshot>&) override {
        if (!visible) return;
        if (mothersMode_)
            mothers_->onSample();
        else
            timeline_->onSample();
    }

    void onOptionsChanged() override {
        timeline_->layout();
        mothers_->layout();
        invalidate();
    }

    void saveState() override { timeline_->saveLayout(); }

    bool onCommand(const KeyEvent& e) override {
        if (e.mods.ctrl && e.vk == 'S') {
            if (!mothersMode_) timeline_->saveAs(false);
            return true;
        }
        if (e.vk == VK_F5) refresh();   // (not taken: the program's own refresh, of the samples, is wanted as well)
        return false;
    }

    void layout() override {
        Rect r = bounds;
        r.takeTop(kToolbarHeight);
        for (Button* b : {shortBtn_, exportBtn_, bootBtn_})
            b->setVisible(!mothersMode_);
        for (Button* b : {locationBtn_, disableBtn_, endTreeBtn_})
            b->setVisible(mothersMode_);
        barEnd_ = mothersMode_ ? layoutToolbar({mode_, locationBtn_, disableBtn_, endTreeBtn_, moreBtn_})
                               : layoutToolbar({mode_, shortBtn_, exportBtn_, bootBtn_, moreBtn_});
        if (banner_->visible) banner_->setBounds(r.takeTop(ElevationBanner::kHeight));
        timeline_->setVisible(!mothersMode_);
        mothers_->setVisible(mothersMode_);
        timeline_->setBounds(r);
        mothers_->setBounds(r);
    }

    void paint(Canvas& c) override {
        paintToolbarBackground(c);
        paintToolbarSummary(c, *this, barEnd_, mothersMode_ ? mothers_->summary() : timeline_->summary());
        paintChildren(c);
        c.hline(bounds.x, bounds.r(), bounds.y + kToolbarHeight - c.onePx(), c.theme().hairline);
    }

private:
    void buildToolbar() {
        mode_ = add<Segmented>();
        mode_->scriptId = L"history.mode";
        mode_->accessName = L"Show";
        mode_->options = {
            {L"Timeline", icon::Clock, L"Every process that started, also those that have gone", L"history.timeline"},
            {L"Mothers", icon::Tree, L"Programs that start others and leave, or keep launching short-lived ones",
             L"history.mothers"}};
        mode_->onChange = [this](int index) {
            setMode(index == 1);
        };

        // for the timeline
        shortBtn_ = add<Button>(L"Short-lived", icon::Stopwatch, Button::Style::Standard);
        shortBtn_->tip = format(L"Only processes that lived less than %.0f seconds", kShortLivedSeconds);
        shortBtn_->onClick = [this] {
            timeline_->setShortLivedOnly(!timeline_->shortLivedOnly());
        };
        exportBtn_ = add<Button>(L"Export", icon::Save, Button::Style::Standard);
        exportBtn_->dropdown = true;
        exportBtn_->tip = L"Save the listed processes as CSV or JSON  (Ctrl+S)";
        exportBtn_->onClick = [this] {
            exportMenu();
        };
        bootBtn_ = add<Button>(L"From boot", icon::Startup, Button::Style::Standard);
        bootBtn_->onClick = [this] {
            toggleBootCapture();
        };

        // for the mothers, each about the selected program
        locationBtn_ = add<Button>(L"Open file location", icon::Folder, Button::Style::Standard);
        locationBtn_->onClick = [this] {
            if (const MotherGroup* g = mothers_->selected()) openLocation(cx_, g->path);
        };
        disableBtn_ = add<Button>(L"Disable what starts it", icon::Cancel, Button::Style::Standard);
        disableBtn_->onClick = [this] {
            if (const MotherGroup* g = mothers_->selected())
                disableOrigin(cx_, g->restartedBy, g->restartedById, g->name, mothers_->alive());
        };
        endTreeBtn_ = add<Button>(L"End the tree", icon::Stop, Button::Style::Danger);
        endTreeBtn_->onClick = [this] {
            if (const MotherGroup* g = mothers_->selected()) endTree(cx_, *g);
        };

        moreBtn_ = add<Button>(L"", icon::More, Button::Style::Subtle);
        moreBtn_->tip = L"More";
        moreBtn_->onClick = [this] {
            moreMenu();
        };

        shortBtn_->scriptId = L"history.short";
        exportBtn_->scriptId = L"history.export";
        bootBtn_->scriptId = L"history.fromboot";
        locationBtn_->scriptId = L"history.location";
        disableBtn_->scriptId = L"history.disable";
        endTreeBtn_->scriptId = L"history.endtree";
        moreBtn_->scriptId = L"history.more";
    }

    void refresh() {
        if (mothersMode_)
            mothers_->refresh();
        else
            timeline_->refresh();
    }

    // ---------------------------------------------------------------- which view, and its filter
    void setMode(bool mothers) {
        if (mothers == mothersMode_) return;
        mothersMode_ = mothers;
        mode_->select(mothers ? 1 : 0);
        // Each view has its own use for the filter box: it starts out empty.
        setFilterBox(L"");
        timeline_->setFilter(L"");
        mothers_->setFilter(L"");
        layout();
        if (Window* w = window()) w->setFocus(defaultFocus());
        refresh();
        syncButtons();
    }

    void setFilterBox(const std::wstring& text) {
        filterText_ = text;
        cx_.host.setSearchText(text);
    }

    void showTimeline(const std::wstring& filter) {
        setMode(false);
        setFilterBox(filter);
        timeline_->setFilter(filter);
    }

    void syncButtons() {
        shortBtn_->setChecked(timeline_->shortLivedOnly());
        const MotherGroup* g = mothersMode_ ? mothers_->selected() : nullptr;
        locationBtn_->setEnabled(g && !g->path.empty());
        const std::wstring entry = g ? originEntryText(g->restartedBy) : std::wstring();
        disableBtn_->setEnabled(!entry.empty());
        disableBtn_->tip = entry.empty() ? std::wstring(L"What starts the selected program is not known by name")
                                         : L"Disable " + entry;
        const size_t running = g ? g->runningTree.size() : 0;
        endTreeBtn_->setEnabled(running != 0);
        endTreeBtn_->tip = running ? format(L"End the %zu processes of it that are still running", running)
                                   : std::wstring(L"Nothing of the selected program is running");
        invalidate();
    }

    // ---------------------------------------------------------------- menus
    void exportMenu() {
        Window* w = window();
        if (!w) return;
        Menu m;
        m.add(L"Export as CSV\u2026\tCtrl+S", [this] { timeline_->saveAs(false); }).enable(timeline_->canSave());
        m.add(L"Export as JSON\u2026", [this] { timeline_->saveAs(true); }).enable(timeline_->canSave());
        popupWhileAlive(alive_, m, *w, Point{exportBtn_->bounds.x, exportBtn_->bounds.b()});
    }

    void moreMenu() {
        Window* w = window();
        if (!w) return;
        Menu m;
        m.add(L"Refresh\tF5", [this] { refresh(); });
        m.add(importing_ ? L"Reading what Windows recorded from boot\u2026" : L"Read what Windows recorded from boot",
              [this] { importBoot(); })
            .enable(bootOn_ && cx_.run.elevated && !importing_);
        m.add(timeline_->notSaved() ? L"Why the history is not saved\u2026" : L"Where the history is kept\u2026",
              [this, w] {
                  showMessage(*w, timeline_->notSaved() ? L"The history is not saved" : L"Where the history is kept",
                              timeline_->whereKept());
              });
        m.sep();
        m.add(L"Clear the history\u2026", [this] { clearHistory(); }).enable(timeline_->total() != 0);
        popupWhileAlive(alive_, m, *w, Point{moreBtn_->bounds.x, moreBtn_->bounds.b()});
    }

    void clearHistory() {
        Window* w = window();
        if (!w) return;
        showConfirm(*w, L"Clear the process history?",
                    L"The records of ended processes and the history files are deleted.", L"Clear", true,
                    whileAlive(alive_, [this] {
                        cx_.work.run(
                            alive_, [&history = cx_.history] { return history.clear(); },
                            [this](std::wstring* error) {
                                if (Window* win = window()) {
                                    if (!error)
                                        win->toast(std::wstring(L"The history was not cleared: ") + kNoMeans, true);
                                    else if (!error->empty())
                                        win->toast(*error, true);
                                    else
                                        win->toast(L"Process history cleared");
                                }
                                refresh();
                            });
                    }));
    }

    // ---------------------------------------------------------------- capture from boot
    void refreshBootState() {
        cx_.work.run(
            alive_, [] { return bootCaptureState(); },
            [this](BootCaptureState* state) {
                if (!state) return;
                bootOn_ = state->on;
                bootBtn_->setChecked(state->on);
                bootBtn_->tip = bootTip(*state);
                invalidate();
            });
    }

    static std::wstring bootTip(const BootCaptureState& state) {
        if (!state.on)
            return format(L"Have Windows record process starts from boot, also while Task Warden is not running. "
                          L"At most %u MB of disk. Needs administrator rights.",
                          bootCaptureMaxMb());
        std::wstring tip = L"Windows records process starts from boot, also while Task Warden is not running";
        if (!state.commandLines) tip += L" (without command lines on this version of Windows)";
        return tip + L". Click to turn it off.";
    }

    void toggleBootCapture() {
        cx_.host.toggleBootCapture(whileAlive(alive_, [this] { refreshBootState(); }));
    }

    void importBoot() {
        if (importing_) return;
        struct Imported {
            std::wstring error;
            size_t added = 0;
        };
        cx_.work.run(
            alive_,
            [&history = cx_.history] {
                Imported r;
                r.error = importBootCapture(history, r.added);
                return r;
            },
            [this](Imported* r) {
                importing_ = false;
                if (Window* w = window()) {
                    if (!r)
                        w->toast(std::wstring(L"What Windows recorded was not read: ") + kNoMeans, true);
                    else if (!r->error.empty())
                        w->toast(r->error, true);
                    else
                        w->toast(format(L"%s processes added from the boot-time trace", fmtCount(r->added).c_str()));
                }
                refresh();
            });
        importing_ = true;
    }

    Segmented* mode_ = nullptr;
    Button *shortBtn_ = nullptr, *exportBtn_ = nullptr, *bootBtn_ = nullptr, *moreBtn_ = nullptr;
    Button *locationBtn_ = nullptr, *disableBtn_ = nullptr, *endTreeBtn_ = nullptr;
    ElevationBanner* banner_ = nullptr;
    HistoryTimeline* timeline_ = nullptr;
    HistoryMothers* mothers_ = nullptr;
    float barEnd_ = 0;

    std::wstring filterText_;
    bool mothersMode_ = false;
    bool bootOn_ = false, importing_ = false;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}   // namespace

std::unique_ptr<Page> makeHistoryPage(const PageContext& cx) {
    return std::make_unique<HistoryPage>(cx);
}

}   // namespace app
