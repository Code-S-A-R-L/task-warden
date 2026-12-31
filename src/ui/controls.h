// Basic controls: buttons, segmented switch, tabs, scroll bar, splitter, checkbox. The text box, the
// dialogs and the clipboard have headers of their own (ui/controls_*.h) and come along with this one.
#pragma once

#include "ui/item_group.h"
#include "ui/widget.h"

namespace ui {

// All of them can be worked with the keyboard: Tab goes to them, and Space or Enter does what a click
// does. (In a dialog Enter is the answer to its question, and only a button that has the keyboard
// takes it for itself: a box that was just ticked with Space must not be cleared again by the Enter
// that says OK.)

// ---------------------------------------------------------------- Button
class Button : public Widget {
public:
    enum class Style { Standard, Accent, Subtle, Danger };

    Button() = default;
    Button(std::wstring caption, wchar_t icon = 0, Style look = Style::Standard)
        : text_(std::move(caption)), glyph_(icon), style_(look) {}

    // Read-only: see Widget::visible. The setters ask for a frame when something changes.
    const std::wstring& text = text_;
    const wchar_t& glyph = glyph_;
    const Style& style = style_;
    const bool& checked = checked_;   // toggle visual
    bool dropdown = false;            // draws a chevron
    std::wstring tip;
    std::function<void()> onClick;

    void setText(std::wstring t);
    void setGlyph(wchar_t g);
    void setStyle(Style s);
    void setChecked(bool on);

    // Where there is no room for the caption only the icon is drawn (ShrinkStep::Caption). `text` stays
    // what it is: the tooltip says it, unless there is one that says more.
    bool compact() const { return compact_; }
    void unshrink() override { compact_ = false; }
    float shrink(Canvas& c, ShrinkStep step, float width, float over) override;

    float preferredWidth(Canvas& c) const override;
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onCaptureLost() override;
    void onMouseEnter() override { invalidate(); }
    void onMouseLeave() override { invalidate(); }
    std::wstring tooltip(Point) override { return tip.empty() && !captioned() ? text : tip; }

    // What Space, Enter and other programs do: the same as a click.
    virtual void press();
    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return true; }
    bool focusOnClick() const override { return false; }
    void onFocus(bool) override { invalidate(); }
    FocusCue focusCue() const override;
    Role role() const override { return Role::Button; }
    void describe(PartInfo& out) const override;
    void act(PartAction what) override;

private:
    bool captioned() const { return !text.empty() && !(compact_ && glyph); }   // is the caption drawn?

    std::wstring text_;
    wchar_t glyph_ = 0;
    Style style_ = Style::Standard;
    bool checked_ = false;
    bool toggles_ = false;   // it shows a state that a press changes (setChecked has been used)
    bool pressed_ = false;
    bool compact_ = false;
};

// ---------------------------------------------------------------- Segmented switch
class Segmented : public ItemGroup {
public:
    struct Option {
        std::wstring text;
        wchar_t glyph = 0;
        std::wstring tip;
        std::wstring id;   // as Widget::scriptId, for this option
    };
    std::vector<Option> options;
    const int& selected = selected_;
    std::function<void(int)> onChange;

    void select(int index);   // without calling onChange
    // Where there is no room for the captions only the icons are drawn (ShrinkStep::Choices): when
    // every option has one.
    void unshrink() override { compact_ = false; }
    float shrink(Canvas& c, ShrinkStep step, float width, float over) override;
    float preferredWidth(Canvas& c) const override;
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseLeave() override {
        hot_ = -1;
        invalidate();
    }
    std::wstring tooltip(Point p) override;

    int itemCount() const override { return (int)options.size(); }
    void describeItem(int index, Item& out) const override;
    void chooseItem(int index) override;
    Role role() const override { return Role::Choices; }
    Role itemRole(int) const override { return Role::Choice; }

private:
    template <class F>
    void eachOption(Canvas& c, F&& f) const;   // f(index, its rectangle), left to right
    int indexAt(Point p) const;
    bool canCompact() const;
    // is its caption drawn?
    bool captioned(const Option& o) const { return !o.text.empty() && !(compact_ && o.glyph); }
    float optionWidth(Canvas& c, const Option& o) const;
    int selected_ = 0;
    int hot_ = -1;
    bool compact_ = false;
};

// ---------------------------------------------------------------- Tab bar (underline style)
class TabBar : public ItemGroup {
public:
    std::vector<std::wstring> tabs;
    std::vector<std::wstring> ids;   // as Widget::scriptId, one for each tab; those after the last one here have none
    const int& selected = selected_;
    std::function<void(int)> onChange;

    void select(int index);   // without calling onChange
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseLeave() override {
        hot_ = -1;
        invalidate();
    }

    int itemCount() const override { return (int)tabs.size(); }
    void describeItem(int index, Item& out) const override;
    void chooseItem(int index) override;
    Role role() const override { return Role::Tabs; }
    Role itemRole(int) const override { return Role::Tab; }

protected:
    FocusCue cueAround(const Rect& item) const override { return FocusCue{item.inset(1, 3)}; }

private:
    template <class F>
    void eachTab(Canvas& c, F&& f) const;   // f(index, its rectangle), left to right
    int indexAt(Point p) const;
    int selected_ = 0;
    int hot_ = -1;
};

// ---------------------------------------------------------------- Scroll bar (thin overlay style)
class ScrollBar : public Widget {
public:
    static constexpr float kThickness = 12;   // the strip the pointer finds it in

    explicit ScrollBar(bool vertical = true) : vertical_(vertical) {}
    std::function<void(double)> onScroll;   // the offset the user wants
    // The keyboard can go to it, because nothing else scrolls what it belongs to. Off where the arrow
    // keys do that anyway (a list, a long message): it is then no stop of its own.
    bool takesKeys = true;

    // What it stands for (DIPs): how much there is, how much of it can be seen, where that begins.
    // Asks for no frame: its owner, who scrolls, does. (In double precision: a list of half a
    // million rows is higher than a float can count single steps of.)
    void setRange(double content, double viewport, double pos);
    bool needed() const { return content_ > viewport_ + 0.5; }
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onCaptureLost() override;
    void onMouseEnter() override { invalidate(); }
    void onMouseLeave() override { invalidate(); }

    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return takesKeys && needed(); }
    bool focusOnClick() const override { return false; }
    void onFocus(bool) override { invalidate(); }
    FocusCue focusCue() const override { return FocusCue{bounds, 3}; }
    Role role() const override { return takesKeys ? Role::ScrollBar : Role::None; }
    void describe(PartInfo& out) const override;

private:
    struct Thumb {
        float length = 0;    // of the thumb
        float travel = 0;    // how far it can move in its track
        double maxPos = 0;   // the offset it stands for at the end of the track
        float at = 0;        // where it is now, from the start of the track
    };
    Thumb thumb() const;
    float along(Point p) const { return vertical_ ? p.y - bounds.y : p.x - bounds.x; }

    bool vertical_;
    double content_ = 0, viewport_ = 0, pos_ = 0;
    bool dragging_ = false;
    float dragOffset_ = 0;   // from the start of the thumb to where it was taken hold of
};

// ---------------------------------------------------------------- Splitter handle
class Splitter : public Widget {
public:
    bool horizontal = true;                    // true: a horizontal bar dragged up/down
    std::function<void(float delta)> onDrag;   // delta in DIPs since drag start; 0 again when the drag is given up
    std::function<void()> onDragEnd;

    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseMove(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onCaptureLost() override;
    void onMouseEnter() override { invalidate(); }
    void onMouseLeave() override { invalidate(); }
    HCURSOR cursor(Point) override;

    // The arrow keys move it a little, Page Up and Page Down further, Home and End as far as it goes.
    // To its owner each press is a short drag, begun and ended.
    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return true; }
    bool focusOnClick() const override { return false; }
    void onFocus(bool) override { invalidate(); }
    FocusCue focusCue() const override { return FocusCue{bounds, 2}; }
    Role role() const override { return Role::Splitter; }
    void describe(PartInfo& out) const override;

private:
    bool dragging_ = false;
    Point start_;
};

// ---------------------------------------------------------------- Checkbox
class Checkbox : public Widget {
public:
    Checkbox() = default;
    explicit Checkbox(std::wstring caption, bool on = false) : text(std::move(caption)), checked_(on) {}
    std::wstring text;
    const bool& checked = checked_;
    std::function<void(bool)> onChange;

    void setChecked(bool on);   // without calling onChange

    float preferredWidth(Canvas& c) const override;
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onMouseEnter() override { invalidate(); }
    void onMouseLeave() override { invalidate(); }

    void press();   // what a click does: the other state, and onChange
    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return true; }
    bool focusOnClick() const override { return false; }
    void onFocus(bool) override { invalidate(); }
    FocusCue focusCue() const override { return FocusCue{bounds.inset(-4, 0)}; }
    Role role() const override { return Role::CheckBox; }
    void describe(PartInfo& out) const override;
    void act(PartAction what) override;

private:
    bool checked_ = false;
};

}   // namespace ui

#include "ui/controls_clipboard.h"
#include "ui/controls_dialogs.h"
#include "ui/controls_textbox.h"
