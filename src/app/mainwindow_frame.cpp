#include "app/mainwindow_frame.h"

#include "app/instance.h"
#include "app/mainwindow.h"
#include "core/resilience.h"
#include "ui/canvas_context.h"
#include "ui/graph.h"

namespace app {

using namespace tw;
namespace icon = ui::icon;
using ui::Align;
using ui::Button;
using ui::Canvas;
using ui::Color;
using ui::Font;
using ui::KeyEvent;
using ui::MouseButton;
using ui::MouseEvent;
using ui::Point;
using ui::Rect;
using ui::Series;
using ui::TextBox;
using ui::Theme;
using ui::VAlign;
using ui::Widget;

namespace {
constexpr float kStatusHeight = 28.f;
// The built-in font of safe graphics is wider than Segoe UI: give the page names the room they need.
constexpr float kRailWidth = 72.f, kSafeRailWidth = 92.f;
}   // namespace

std::wstring intervalLabel(int ms) {
    if (ms <= 0) return L"Paused";
    if (ms < 1000) return fmtNumber(ms / 1000.0, 1) + L" s";
    return format(L"%d s", ms / 1000);
}

// ================================================================ navigation rail
NavRail::NavRail(MainWindow& w) : win_(w) {
    accessName = L"Pages";
    scriptId = L"pages";
}

void NavRail::layout() {
    // Every page and Settings must fit, whatever the height of the window: when there is not room for
    // all at full size the items close up, and below a certain size they lose their captions (the
    // tooltip still names them).
    constexpr float kFullStep = 54.f, kSmallestStep = 26.f, kCaptionStep = 50.f;
    const int count = win_.pageCount();
    const float step = std::clamp((bounds.h - 12) / (float)(count + 1), kSmallestStep, kFullStep);
    captions_ = step >= kCaptionStep;
    items_.clear();
    for (int i = 0; i < count; ++i)
        items_.push_back(Rect{bounds.x + 6, bounds.y + 6 + step * (float)i, bounds.w - 12, step - 2});
    settings_ = Rect{bounds.x + 6, bounds.b() - 4 - step, bounds.w - 12, step - 2};
}

void NavRail::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.plane);
    for (int i = 0; i < (int)items_.size(); ++i)
        drawItem(c, items_[(size_t)i], win_.pageGlyph(i), win_.pageName(i).c_str(), i == win_.currentIndex(),
                 i == hot_);
    drawItem(c, settings_, icon::Settings, L"Settings", false, hot_ == kSettings);
    c.vline(bounds.r() - c.onePx(), bounds.y, bounds.b(), t.hairline);
}

void NavRail::drawItem(Canvas& c, const Rect& r, wchar_t glyph, const wchar_t* label, bool selected, bool hot) const {
    const Theme& t = c.theme();
    if (selected)
        c.fillRound(r, kItemRadius, t.dark ? Color::hex(0xffffff, 0.075f) : Color::hex(0x000000, 0.06f));
    else if (hot)
        c.fillRound(r, kItemRadius, t.hover);
    const float mark = std::min(22.f, r.h * 0.45f);
    if (selected) c.fillRound(Rect{r.x, r.y + (r.h - mark) / 2, 3, mark}, 1.5f, t.accent);
    const Color ink = selected || hot ? t.text : t.text2;
    if (!captions_) {
        c.glyph(glyph, r, selected ? t.accent : ink, Font::Icon);
        return;
    }
    c.glyph(glyph, Rect{r.x, r.y + 7, r.w, 22}, selected ? t.accent : ink, Font::Icon);
    c.text(label, Rect{r.x - 4, r.y + 30, r.w + 8, 16}, ink, Font::Small, Align::Center, VAlign::Center, false);
}

int NavRail::indexAt(Point p) const {
    if (settings_.contains(p)) return kSettings;
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[(size_t)i].contains(p)) return i;
    return kNone;
}

bool NavRail::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    pressed_ = indexAt(e.pos);
    return true;
}

void NavRail::onMouseUp(const MouseEvent& e) {
    const int pressed = pressed_;
    pressed_ = kNone;
    if (pressed == kNone || indexAt(e.pos) != pressed) return;
    chooseItem(pressed == kSettings ? settingsItem() : pressed);
}

void NavRail::onMouseMove(const MouseEvent& e) {
    const int i = indexAt(e.pos);
    if (i == hot_) return;
    hot_ = i;
    invalidate();
}

void NavRail::onMouseLeave() {
    hot_ = kNone;
    invalidate();
}

std::wstring NavRail::hintFor(int index) const {
    if (index == kSettings) return L"Settings and options  (F10)";
    if (index < 0 || index >= win_.pageCount()) return {};
    return index < 9 ? format(L"%s  (Ctrl+%d)", win_.pageName(index).c_str(), index + 1) : win_.pageName(index);
}

void NavRail::describeItem(int index, Item& out) const {
    if (index == settingsItem()) {
        out.name = L"Settings";
        out.id = L"settings";
        out.help = hintFor(kSettings);
        out.bounds = settings_;
        out.kind = Item::Kind::Acts;
        return;
    }
    out.name = win_.pageName(index);
    out.id = L"page." + toLower(out.name);
    out.help = hintFor(index);
    out.bounds = items_[(size_t)index];
    out.selected = index == win_.currentIndex();
}

void NavRail::chooseItem(int index) {
    if (index == settingsItem())
        win_.showSettingsMenu(settingsMenuPoint());
    else
        win_.showPage(index);
}

// (There is one menu here, whichever item the keyboard is on.)
bool NavRail::openItemMenu(int) {
    win_.showSettingsMenu(settingsMenuPoint());
    return true;
}

Point NavRail::settingsMenuPoint() const {
    // the menu is much taller than what is below the item: begin this far above it
    constexpr float kMenuAbove = 180.f;
    return Point{settings_.r() + 4, settings_.y - kMenuAbove};
}

// ================================================================ status bar
namespace {
constexpr wchar_t kNoSampleYet[] = L"Collecting data\u2026";
constexpr wchar_t kBetween[] = L"    ";   // between two things the bar says
constexpr wchar_t kMeterHint[] = L"Open in Performance";
}   // namespace

StatusBar::StatusBar(MainWindow& w) : win_(w) {
    scriptId = L"status";
}

std::wstring StatusBar::notice() const {
    if (win_.buildWaiting()) {
        if (!win_.waitingBuild()) return L"Another build is installed: restart Task Warden to use it (Settings)";
        return L"Task Warden " + buildText(*win_.waitingBuild()) + L" is installed: restart to use it (Settings)";
    }
    if (win_.app().run.rescueChild) return L"Rescue screen: Esc returns to your desktop";
    if (budget() == Budget::Survival) return L"Windows is out of memory: showing essentials only";
    if (budget() == Budget::Lean) return L"Windows is low on memory: extras paused";
    if (steppedBack()) return L"Busy: running at normal priority";
    if (recoveryRung() != RecoveryRung::Everything) return L"Essentials only (restarted after a problem)";
    if (const OtherCopy* other = win_.otherCopy())
        return L"Another copy of Task Warden is running as well (" + buildText(other->build) + L")";
    return {};
}

std::wstring StatusBar::updateState() const {
    if (win_.listsHeld()) return L"Lists held while Ctrl is down";
    const int refreshMs = win_.app().opt.refreshMs;
    return refreshMs <= 0 ? std::wstring(L"Updates paused") : L"Updating every " + intervalLabel(refreshMs);
}

namespace {
constexpr float kBarPad = 12, kMeterGap = 22, kSparkWidth = 44, kPartGap = 6;
}

void StatusBar::measure(Canvas& c) {
    measured_ = true;
    meters_.clear();
    const App& app = win_.app();
    const auto snap = app.snap;
    if (!snap) return;
    const SystemStats& s = snap->sys;

    // Right side: what there is to say about the program's state, then how it updates and as whom it runs.
    state_ = notice();
    if (!state_.empty()) state_ += kBetween;
    state_ += updateState() + kBetween + (app.run.elevated ? L"Administrator" : L"Standard user");
    stateWidth_ = c.textWidth(state_, Font::Small);
    const float limit = bounds.r() - stateWidth_ - 30;

    // Left side, as far as there is room.
    float x = bounds.x + kBarPad;
    counts_ = format(L"%s processes    %s threads    %s handles", fmtCount(snap->totals.processes).c_str(),
                     fmtCount(snap->totals.threads).c_str(), fmtCount(snap->totals.handles).c_str());
    countsWidth_ = c.textWidth(counts_, Font::Small);
    if (x + countsWidth_ < limit)
        x += countsWidth_ + 26;
    else
        countsWidth_ = 0;
    const auto meter = [&](const wchar_t* label, std::wstring value, const Ring& ring, float max, Series color,
                           DeviceType device) {
        Meter m{label, std::move(value), &ring, max, color, device};
        m.labelWidth = c.textWidth(m.label, Font::Small);
        m.valueWidth = std::max(c.textWidth(m.value, Font::SmallBold), 30.f);
        const float total = m.labelWidth + kPartGap + m.valueWidth + kPartGap + kSparkWidth;
        if (x + total > limit) return;
        m.hit = Rect{x - kPartGap, bounds.y + 2, total + 2 * kPartGap, bounds.h - 4};
        meters_.push_back(std::move(m));
        x += total + kMeterGap;
    };
    const PerfSeries& h = *app.series;
    meter(L"CPU", format(L"%.0f%%", s.cpu.usage), h.cpu, 100, Series::Blue, DeviceType::Cpu);
    meter(L"Memory", format(L"%.0f%%", s.mem.usedPct), h.memPct, 100, Series::Violet, DeviceType::Memory);
    if (!s.disks.empty()) {
        float busiest = 0;
        for (const auto& d : s.disks)
            busiest = std::max(busiest, d.activePct);
        meter(L"Disk", format(L"%.0f%%", busiest), h.diskActiveMax, 100, Series::Aqua, DeviceType::Disk);
    }
    if (!s.nets.empty()) {
        double bytes = 0;
        for (const auto& n : s.nets)
            bytes += n.sendBps + n.recvBps;
        meter(L"Network", fmtBitRate(bytes * 8), h.netTotal, 0, Series::Orange, DeviceType::Network);
    }
    if (!s.gpus.empty()) {
        float busiest = 0;
        for (const auto& g : s.gpus)
            busiest = std::max(busiest, g.usage);
        meter(L"GPU", format(L"%.0f%%", busiest), h.gpuMax, 100, Series::Magenta, DeviceType::Gpu);
    }
}

void StatusBar::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.plane);
    c.hline(bounds.x, bounds.r(), bounds.y, t.hairline);
    measure(c);
    if (!win_.app().snap) {
        c.text(kNoSampleYet, bounds.inset(kBarPad, 0), t.text2, Font::Small);
        return;
    }
    c.text(state_, Rect{bounds.r() - stateWidth_ - kBarPad, bounds.y, stateWidth_ + 2, bounds.h}, t.text2, Font::Small);
    if (countsWidth_ > 0)
        c.text(counts_, Rect{bounds.x + kBarPad, bounds.y, countsWidth_ + 2, bounds.h}, t.text2, Font::Small);
    for (int i = 0; i < (int)meters_.size(); ++i) {
        const Meter& m = meters_[(size_t)i];
        if (i == hot_) c.fillRound(m.hit, 4, t.hover);
        float x = m.hit.x + kPartGap;
        c.text(m.label, Rect{x, bounds.y, m.labelWidth + 2, bounds.h}, t.text2, Font::Small);
        x += m.labelWidth + kPartGap;
        c.text(m.value, Rect{x, bounds.y, m.valueWidth + 2, bounds.h}, t.text, Font::SmallBold);
        x += m.valueWidth + kPartGap;
        drawSparkline(c, Rect{x, bounds.y + 7, kSparkWidth, bounds.h - 14}, *m.ring, 60, m.max, t.series[m.color]);
    }
}

int StatusBar::hitAt(Point p) {
    // (Between a change of size and the next frame, where things are about to be is what counts.)
    if (!measured_) measure(win_.canvas());
    for (int i = 0; i < (int)meters_.size(); ++i)
        if (meters_[(size_t)i].hit.contains(p)) return i;
    return -1;
}

bool StatusBar::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    pressed_ = hitAt(e.pos);
    return true;
}

void StatusBar::onMouseUp(const MouseEvent& e) {
    const int pressed = pressed_;
    pressed_ = -1;
    if (pressed >= 0 && hitAt(e.pos) == pressed) chooseItem(pressed);
}

void StatusBar::onMouseMove(const MouseEvent& e) {
    const int i = hitAt(e.pos);
    if (i == hot_) return;
    hot_ = i;
    invalidate();
}

void StatusBar::onMouseLeave() {
    hot_ = -1;
    invalidate();
}

std::wstring StatusBar::tooltip(Point p) {
    return hitAt(p) >= 0 ? kMeterHint : L"";
}

void StatusBar::describeItem(int index, Item& out) const {
    const Meter& m = meters_[(size_t)index];
    out.name = std::wstring(m.label) + L" " + m.value;
    out.id = L"status." + toLower(m.label);
    out.help = kMeterHint;
    out.bounds = m.hit;
    out.kind = Item::Kind::Acts;
}

void StatusBar::chooseItem(int index) {
    win_.goToPerformance(meters_[(size_t)index].device);
}

u64 StatusBar::itemKey(int index) const {
    return static_cast<u64>(meters_[(size_t)index].device);
}

int StatusBar::itemOfKey(u64 key) const {
    const auto at = std::find_if(meters_.begin(), meters_.end(),
                                 [key](const Meter& m) { return static_cast<u64>(m.device) == key; });
    return at == meters_.end() ? -1 : static_cast<int>(at - meters_.begin());
}

// All that the bar says beside its meters, also what there is no room for.
void StatusBar::describe(ui::PartInfo& out) const {
    ItemGroup::describe(out);
    out.name = state_.empty() ? std::wstring(kNoSampleYet) : state_ + kBetween + counts_;
}

// ================================================================ in the place of a page that has stopped
namespace {
constexpr float kNoticeWidth = 520, kNoticePad = 24, kNoticeLine = 24, kNoticeText = 96;
}

PageNotice::PageNotice() {
    setVisible(false);
    retry_ = add<Button>(L"Try again", icon::Refresh, Button::Style::Standard);
    retry_->scriptId = L"page.retry";
    retry_->onClick = [this] {
        if (onRetry) onRetry();
    };
}

void PageNotice::set(std::wstring title, std::wstring detail) {
    title_ = std::move(title);
    detail_ = std::move(detail);
}

void PageNotice::layout() {
    const float w = std::min(kNoticeWidth, bounds.w - 2 * kNoticePad);
    retry_->setBounds(Rect{bounds.cx() - w / 2, bounds.y + bounds.h / 3 + kNoticeLine + kNoticeText, 120, 30});
}

void PageNotice::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.surface);
    const float w = std::min(kNoticeWidth, bounds.w - 2 * kNoticePad), x = bounds.cx() - w / 2,
                y = bounds.y + bounds.h / 3;
    c.text(title_, Rect{x, y, w, kNoticeLine}, t.text, Font::Subtitle);
    c.textWrapped(detail_, Rect{x, y + kNoticeLine + 4, w, kNoticeText - 8}, t.text2, Font::Body);
    paintChildren(c);
}

// ================================================================ the root of the window's widgets
void RootView::build() {
    notice = add<PageNotice>();
    rail_ = add<NavRail>(win_);
    status_ = add<StatusBar>(win_);
    search = add<TextBox>();
    search->leadingGlyph = icon::Search;
    search->onChange = [this](const std::wstring& text) {
        if (Page* p = win_.currentPage()) p->onFilter(text);
    };
    const auto intoTheList = [this] {
        Page* p = win_.currentPage();
        Widget* list = p ? p->defaultFocus() : nullptr;
        if (list) win_.setFocus(list);
        return list != nullptr;
    };
    // Down / Enter jump from the filter box into the list.
    search->onKeyPreview = [intoTheList](const KeyEvent& e) {
        return (e.vk == VK_DOWN || e.vk == VK_RETURN) && intoTheList();
    };
    search->onEscape = [intoTheList] {
        intoTheList();
    };
    run_ = add<Button>(L"", icon::Add, Button::Style::Subtle);
    run_->tip = L"Run new task  (Ctrl+N)";
    run_->onClick = [this] {
        win_.runNewTask();
    };
    speed_ = add<Button>(L"1 s", (wchar_t)0, Button::Style::Subtle);
    speed_->dropdown = true;
    speed_->tip = L"Update speed";
    speed_->onClick = [this] {
        showSpeedMenu();
    };
    pause_ = add<Button>(L"", icon::Pause, Button::Style::Subtle);
    pause_->onClick = [this] {
        win_.togglePause();
    };
    pin_ = add<Button>(L"", icon::Pin, Button::Style::Subtle);
    pin_->tip = L"Always on top";
    pin_->onClick = [this] {
        win_.setAlwaysOnTop(!win_.app().opt.alwaysOnTop);
    };
    admin_ = add<Button>(L"", icon::Shield, Button::Style::Subtle);
    admin_->tip = L"Restart as administrator to see and control every process";
    admin_->onClick = [this] {
        win_.restartElevated();
    };
    admin_->setVisible(!win_.app().run.elevated && !win_.app().run.rescueChild);
    search->scriptId = L"search";
    run_->scriptId = L"run";
    speed_->scriptId = L"speed";
    speed_->accessName = L"Update speed";
    pause_->scriptId = L"pause";
    pause_->accessName = L"Pause updates";   // (whether they are is said beside it; the hint says what a press does)
    pin_->scriptId = L"top";
    admin_->scriptId = L"admin";
    syncButtons();
}

void RootView::showSpeedMenu() {
    ui::Menu m;
    const int now = win_.app().opt.refreshMs;
    for (int ms : kUpdateSpeeds)
        m.add(L"Every " + intervalLabel(ms), [this, ms] { win_.setRefreshInterval(ms); })
            .named(format(L"speed.%d", ms))
            .radioCheck(now == ms);
    m.sep();
    m.add(L"Paused\tPause", [this] { win_.setRefreshInterval(0); }).named(L"speed.paused").radioCheck(now == 0);
    m.add(L"Refresh now\tF5", [this] { win_.app().refreshNow(); }).named(L"speed.now");
    m.popup(win_, Point{speed_->bounds.x, speed_->bounds.b() + 2});
}

void RootView::syncButtons() {
    const Options& o = win_.app().opt;
    const bool paused = o.refreshMs <= 0;
    speed_->setText(intervalLabel(o.refreshMs));
    pause_->setGlyph(paused ? icon::Play : icon::Pause);
    pause_->tip = paused ? L"Resume updates  (Pause)" : L"Pause updates  (Pause)";
    pause_->setChecked(paused);
    pin_->setGlyph(o.alwaysOnTop ? icon::Pinned : icon::Pin);
    pin_->setChecked(o.alwaysOnTop);
}

void RootView::pageChanged() {
    rail_->accessChanged(ui::AccessChange::Selection);
}

void RootView::layout() {
    Rect r = bounds;
    status_->setBounds(r.takeBottom(kStatusHeight));
    rail_->setBounds(r.takeLeft(win_.graphics().safeGraphics() ? kSafeRailWidth : kRailWidth));
    const float h = 30, y = r.y + (Page::kToolbarHeight - h) / 2;
    float x = r.r() - 10;
    const auto place = [&](Widget* w, float width) {
        if (!w->visible) return;
        x -= width;
        w->setBounds(Rect{x, y, width, h});
        x -= 4;
    };
    place(admin_, 32);
    place(pin_, 32);
    place(pause_, 32);
    place(speed_, 64);
    place(run_, 32);
    x -= 4;
    place(search, std::clamp(r.w * 0.22f, 130.f, 280.f));
    const float reserve = r.r() - x + 8;
    for (int i = 0; i < win_.pageCount(); ++i) {
        Page* p = win_.page(i);
        if (!p) continue;
        p->reserveRight = reserve;
        if (p->visible) p->setBounds(r);
    }
    if (notice->visible) notice->setBounds(r);
}

void RootView::paint(Canvas& c) {
    c.fill(bounds, c.theme().plane);
    paintChildren(c);
    // A filter the page does not understand shows as such where it was typed.
    if (const Page* p = win_.currentPage(); p && !p->filterProblem().empty())
        c.strokeRound(search->bounds, 5, c.theme().critical, 1);
}

}   // namespace app
