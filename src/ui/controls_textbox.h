// A one-line text box. Typing is normally handled by a native EDIT control that lies over it while it
// is on screen: input methods, selections and undo come with that. When Windows has none to give
// (safe graphics, or out of window handles) the box edits its own text.
#pragma once

#include "ui/widget.h"

namespace ui {

constexpr size_t kMaxBoxText = 4096;   // characters a user can type or paste into a text box

// The text of a box that edits itself: enough to type, correct and paste a filter, with no
// selection but "all of it". Knows nothing of windows or of drawing.
class LineEditor {
public:
    enum class Did { Nothing, Moved, Changed };

    const std::wstring& text() const { return text_; }
    size_t caret() const { return caret_; }
    bool allSelected() const { return allSelected_; }

    void set(std::wstring_view t);   // the caret goes to the end
    void selectAll();
    void caretToEnd();
    // in place of the selection, as far as there is room; whether the text changed
    bool insert(std::wstring_view t);
    Did key(const KeyEvent& e);   // caret movement and deletion. Nothing: not such a key

private:
    Did erase(size_t from, size_t to);

    std::wstring text_;
    size_t caret_ = 0;
    bool allSelected_ = false;
};

class TextBox : public Widget, public EditHost {
public:
    TextBox() = default;
    ~TextBox() override;

    std::wstring placeholder;
    wchar_t leadingGlyph = 0;
    bool showClear = true;
    // Esc empties the box first (a filter); off: it goes straight to the dialog around it
    bool escClears = true;
    float desiredWidth = 0;   // intrinsic width when placed in a toolbar
    std::function<void(const std::wstring&)> onChange;
    std::function<void()> onSubmit;
    std::function<void()> onEscape;                      // called when Esc is pressed on an empty box
    std::function<bool(const KeyEvent&)> onKeyPreview;   // return true to consume

    const std::wstring& text() const { return line_.text(); }
    void setText(std::wstring_view t, bool notify = false);
    void selectAll();

    float preferredWidth(Canvas&) const override { return desiredWidth; }
    float shrink(Canvas& c, ShrinkStep step, float width, float over) override;
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    void onMouseUp(const MouseEvent& e) override;
    void onCaptureLost() override { clearPressed_ = false; }
    void onFocus(bool focused) override;
    bool onKey(const KeyEvent& e) override;
    bool onChar(wchar_t ch) override;
    bool focusable() const override { return true; }
    HCURSOR cursor(Point p) override;
    void onAppearanceChanged() override;
    void onRemoved() override;
    // (what is typed next takes the place of what is there, as in every dialog)
    void onTabbedTo() override { selectAll(); }
    Role role() const override { return Role::Edit; }
    void describe(PartInfo& out) const override;
    void setValue(const std::wstring& t) override;
    HWND nativeControl() const override { return edit_ && IsWindowVisible(edit_) ? edit_ : nullptr; }

    // EditHost
    Color editTextColor() override;
    Color editBackColor() override;
    void editChanged() override;
    void placeEdit(const RECT* textPx) override;

private:
    // Who shows and edits the text in a given frame. Decided here and nowhere else.
    enum class Shown { StaticText, OwnEditor, NativeEdit };
    Shown shownAs(const Canvas& c) const;
    bool selfEditing() const;   // no native control is to be had
    void paintOwnEditor(Canvas& c, const Rect& at, bool focused) const;

    static LRESULT CALLBACK editProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT editMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void editGone(HWND hwnd);
    void paintPlaceholder(HWND hwnd);
    void deleteWordInEdit(HWND hwnd);
    void ensureEdit();
    void dropEdit();
    Rect clearRect() const;
    bool handleEditKey(const KeyEvent& e);
    void notifyChanged();

    LineEditor line_;   // the text, whoever edits it
    HWND edit_ = nullptr;
    WNDPROC editBase_ = nullptr;   // the control's own window procedure, which ours stands in front of
    RECT lastPx_{};
    bool editFailed_ = false;
    bool settingText_ = false;
    bool clearPressed_ = false;
};

}   // namespace ui
