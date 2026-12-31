// What surrounds the pages in the main window: the navigation rail on the left, the status bar at the
// bottom, the search box and the global buttons at the top right - and what is shown in the place of
// a page that has stopped.
#pragma once

#include "core/ring.h"
#include "ui/controls.h"
#include "ui/graph.h"
#include "views/pages.h"

namespace app {

class MainWindow;

// The update speeds on offer, in milliseconds.
inline constexpr int kUpdateSpeeds[] = {500, 1000, 2000, 5000, 10000};
std::wstring intervalLabel(int ms);   // "0.5 s", "2 s", "Paused"
// The zooms on offer, in percent: the steps of the menu, of Ctrl+Plus and Ctrl+Minus and of Ctrl with the wheel.
inline constexpr int kZoomSteps[] = {80, 90, 100, 110, 125, 150, 175, 200};

// ---------------------------------------------------------------- navigation rail
// For the keyboard, and for those who cannot see it, its items are the pages and below them Settings.
class NavRail : public ui::ItemGroup {
public:
    explicit NavRail(MainWindow& w);

    ui::Point settingsMenuPoint() const;   // where the Settings menu opens, whoever asks for it

    void layout() override;
    void paint(ui::Canvas& c) override;
    bool onMouseDown(const ui::MouseEvent& e) override;
    void onMouseUp(const ui::MouseEvent& e) override;
    void onMouseMove(const ui::MouseEvent& e) override;
    void onMouseLeave() override;
    std::wstring tooltip(ui::Point p) override { return hintFor(indexAt(p)); }

    // ItemGroup
    int itemCount() const override { return settingsItem() + 1; }
    void describeItem(int index, Item& out) const override;
    void chooseItem(int index) override;
    bool openItemMenu(int index) override;
    bool vertical() const override { return true; }
    ui::Role role() const override { return ui::Role::Tabs; }
    ui::Role itemRole(int index) const override { return index == settingsItem() ? ui::Role::Button : ui::Role::Tab; }

protected:
    ui::FocusCue cueAround(const ui::Rect& item) const override { return ui::FocusCue{item, kItemRadius}; }

private:
    static constexpr int kNone = -1, kSettings = 1000;   // what indexAt() says besides the number of a page
    static constexpr float kItemRadius = 6;
    void drawItem(ui::Canvas& c, const ui::Rect& r, wchar_t glyph, const wchar_t* label, bool selected, bool hot) const;
    int indexAt(ui::Point p) const;
    int settingsItem() const { return static_cast<int>(items_.size()); }   // its number among the items: the last
    std::wstring hintFor(int index) const;                                 // `index`: as indexAt() says it

    MainWindow& win_;
    std::vector<ui::Rect> items_;   // one for each page
    ui::Rect settings_;
    bool captions_ = true;   // there is room for the names under the icons
    int hot_ = kNone, pressed_ = kNone;
};

// ---------------------------------------------------------------- status bar
// Its items are the meters. The keyboard stays with the meter of one device, also when others come or go.
class StatusBar : public ui::ItemGroup {
public:
    explicit StatusBar(MainWindow& w);

    void layout() override { measured_ = false; }
    void onAppearanceChanged() override { measured_ = false; }
    void paint(ui::Canvas& c) override;
    bool onMouseDown(const ui::MouseEvent& e) override;
    void onMouseUp(const ui::MouseEvent& e) override;
    void onMouseMove(const ui::MouseEvent& e) override;
    void onMouseLeave() override;
    std::wstring tooltip(ui::Point p) override;

    // ItemGroup
    int itemCount() const override { return static_cast<int>(meters_.size()); }
    void describeItem(int index, Item& out) const override;
    void chooseItem(int index) override;
    tw::u64 itemKey(int index) const override;
    int itemOfKey(tw::u64 key) const override;
    ui::Role role() const override { return ui::Role::StatusBar; }
    ui::Role itemRole(int) const override { return ui::Role::Button; }
    void describe(ui::PartInfo& out) const override;

private:
    struct Meter {
        const wchar_t* label;
        std::wstring value;
        const tw::Ring* ring;
        float max;   // of the small graph; 0: whatever the largest value is
        ui::Series color;
        DeviceType device;   // what a click opens on the Performance page
        float labelWidth = 0, valueWidth = 0;
        ui::Rect hit;
    };
    // what the user most needs to know about the state the program is in; mostly nothing
    std::wstring notice() const;
    std::wstring updateState() const;   // "Updating every 1 s", "Updates paused" ...
    void measure(ui::Canvas& c);
    int hitAt(ui::Point p);

    MainWindow& win_;
    // What is shown and where, for painting and for the mouse alike.
    bool measured_ = false;
    std::wstring counts_, state_;
    float countsWidth_ = 0, stateWidth_ = 0;   // 0: no room for it
    std::vector<Meter> meters_;
    int hot_ = -1, pressed_ = -1;
};

// ---------------------------------------------------------------- in the place of a page that has stopped
class PageNotice : public ui::Widget {
public:
    PageNotice();
    void set(std::wstring title, std::wstring detail);
    void layout() override;
    void paint(ui::Canvas& c) override;
    std::function<void()> onRetry;

private:
    std::wstring title_, detail_;
    ui::Button* retry_ = nullptr;
};

// ---------------------------------------------------------------- the root of the window's widgets
class RootView : public ui::Widget {
public:
    explicit RootView(MainWindow& w) : win_(w) {}

    // Adds everything that is not a page. The pages are added before it, so that these lie above them.
    void build();
    void syncButtons();   // after an option they show has changed
    void pageChanged();   // another page is shown: those who cannot see it are told
    ui::Point settingsMenuPoint() const { return rail_->settingsMenuPoint(); }
    void layout() override;
    void paint(ui::Canvas& c) override;

    ui::TextBox* search = nullptr;
    PageNotice* notice = nullptr;

private:
    void showSpeedMenu();

    MainWindow& win_;
    NavRail* rail_ = nullptr;
    StatusBar* status_ = nullptr;
    ui::Button *run_ = nullptr, *speed_ = nullptr, *pause_ = nullptr, *pin_ = nullptr, *admin_ = nullptr;
};

}   // namespace app
