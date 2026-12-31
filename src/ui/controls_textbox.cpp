#include "ui/controls_textbox.h"

#include <cmath>

#include "ui/canvas_context.h"
#include "ui/canvas_text_units.h"
#include "ui/controls_clipboard.h"
#include "ui/controls_words.h"
#include "ui/widget_theme.h"

namespace ui {

namespace {
// Measures of the box, shared by drawing it and finding things in it (DIPs).
constexpr float kPadL = 10, kPadR = 9;
constexpr float kGlyphW = 16, kGlyphStep = 20;   // the icon in front, and how far it pushes the text
constexpr float kClearSize = 20, kClearRight = 26, kClearGap = 3;
constexpr float kRadius = 5;
// in a row that is short of room: enough to see what one types
constexpr float kLeastWidth = 170;

// The place before and after this one in a text, by characters as a reader sees them: a letter with
// its accents, or an emoji made of several, is one step for the caret and is deleted as one.
size_t placeBefore(std::wstring_view s, size_t at) {
    at = std::min(at, s.size());
    if (at > 0) --at;
    while (!textBoundary(s, at))
        --at;   // (the beginning of a text is one)
    return at;
}
size_t placeAfter(std::wstring_view s, size_t at) {
    if (at < s.size()) ++at;
    while (!textBoundary(s, at))
        ++at;   // (so is the end)
    return at;
}

// Where the word before `caret` begins (blanks behind the word count as part of it).
size_t wordStart(std::wstring_view s, size_t caret) {
    size_t i = std::min(caret, s.size());
    while (i > 0 && iswspace(s[i - 1]))
        --i;
    while (i > 0 && !iswspace(s[i - 1]))
        --i;
    return textBoundary(s, i) ? i : placeBefore(s, i);   // (an accent can stand on a blank)
}

std::wstring windowText(HWND hwnd) {
    std::wstring s((size_t)std::max(0, GetWindowTextLengthW(hwnd)), L'\0');
    // (the length asked for may be more than there is)
    if (!s.empty()) s.resize((size_t)std::max(0, GetWindowTextW(hwnd, s.data(), (int)s.size() + 1)));
    return s;
}
}   // namespace

// ================================================================ LineEditor
void LineEditor::set(std::wstring_view t) {
    text_ = t;
    caretToEnd();
}

void LineEditor::selectAll() {
    allSelected_ = !text_.empty();
}

void LineEditor::caretToEnd() {
    caret_ = text_.size();
    allSelected_ = false;
}

bool LineEditor::insert(std::wstring_view t) {
    bool changed = false;
    if (allSelected_) changed = erase(0, text_.size()) == Did::Changed;
    const size_t room = kMaxBoxText - std::min(kMaxBoxText, text_.size());
    if (t.size() > room) t = t.substr(0, placeBefore(t, room + 1));   // (not through the middle of a character)
    if (t.empty()) return changed;
    text_.insert(caret_, t);
    caret_ += t.size();
    return true;
}

LineEditor::Did LineEditor::erase(size_t from, size_t to) {
    allSelected_ = false;
    if (from >= to) return Did::Moved;
    text_.erase(from, to - from);
    caret_ = from;
    return Did::Changed;
}

LineEditor::Did LineEditor::key(const KeyEvent& e) {
    const size_t n = text_.size();
    auto moveTo = [this](size_t to) {
        caret_ = to;
        allSelected_ = false;
        return Did::Moved;
    };
    switch (e.vk) {
        case VK_LEFT: return moveTo(placeBefore(text_, caret_));
        case VK_RIGHT: return moveTo(placeAfter(text_, caret_));
        case VK_HOME: return moveTo(0);
        case VK_END: return moveTo(n);
        case VK_BACK:
            if (allSelected_) return erase(0, n);
            return erase(e.mods.ctrl && !e.mods.alt ? wordStart(text_, caret_) : placeBefore(text_, caret_), caret_);
        case VK_DELETE: return allSelected_ ? erase(0, n) : erase(caret_, placeAfter(text_, caret_));
        default: return Did::Nothing;
    }
}

// ================================================================ TextBox
TextBox::~TextBox() {
    if (Window* w = window()) {
        // first of all: with the control goes the Win32 focus, which must not find its way back
        // here
        w->widgetGone(this);
        w->edits().remove(this);
    }
    dropEdit();
}

bool TextBox::selfEditing() const {
    const Window* w = window();
    return editFailed_ || (w && !w->graphics().capabilities().nativeEdits);
}

TextBox::Shown TextBox::shownAs(const Canvas& c) const {
    const Window* w = window();
    if (!w || !enabled || w->paintingUnderOverlay()) return Shown::StaticText;
    if (selfEditing()) return Shown::OwnEditor;
    return c.leavesControlsOut() ? Shown::NativeEdit : Shown::StaticText;   // (a control is not part of a picture)
}

// Nothing about the box changes: it gets narrower by being laid out narrower.
float TextBox::shrink(Canvas&, ShrinkStep step, float width, float over) {
    return step == ShrinkStep::Room ? std::clamp(over, 0.f, std::max(0.f, width - kLeastWidth)) : 0.f;
}

Rect TextBox::clearRect() const {
    return Rect{bounds.r() - kClearRight, bounds.y + (bounds.h - kClearSize) / 2, kClearSize, kClearSize};
}

void TextBox::paint(Canvas& c) {
    const Theme& t = c.theme();
    Window* w = window();
    const bool focused = isFocused() && !w->paintingUnderOverlay();   // (what has the focus is in a window)
    c.fillRound(bounds, kRadius, t.raised);
    c.strokeRound(bounds, kRadius, focused ? t.accent : t.border, 1);
    float x = bounds.x + kPadL;
    if (leadingGlyph) {
        c.glyph(leadingGlyph, Rect{x - 2, bounds.y, kGlyphW, bounds.h}, t.text2, Font::IconSmall);
        x += kGlyphStep;
    }
    float right = bounds.r() - kPadR;
    if (showClear && !text().empty()) {
        const Rect cr = clearRect();
        if (w && w->hover() == this && cr.contains(w->mousePos())) c.fillRound(cr, 4, t.hover);
        c.glyph(icon::Cancel, cr, t.text2, Font::IconTiny);
        right = cr.x - kClearGap;
    }
    const Rect at{x, bounds.y, std::max(0.f, right - x), bounds.h};
    switch (shownAs(c)) {
        case Shown::StaticText:
            if (text().empty())
                c.text(placeholder, at, t.text3, Font::Body);
            else
                c.text(text(), at, enabled ? t.text : t.text3, Font::Body);
            break;
        case Shown::OwnEditor: paintOwnEditor(c, at, focused); break;
        case Shown::NativeEdit: {
            // The control covers this area and draws the text, or the placeholder (see
            // editMessage). It is made, moved and shown when the frame is finished.
            const float s = c.scale();
            const int h = w->edits().lineHeight(s);
            RECT px;
            px.left = (LONG)std::floor(at.x * s);
            px.right = (LONG)std::floor(at.r() * s);
            px.top = (LONG)std::lround(bounds.cy() * s - h / 2.0);
            px.bottom = px.top + h;
            w->edits().show(this, px);
            break;
        }
    }
}

// Text, caret, and just enough scrolling to keep the caret in view.
void TextBox::paintOwnEditor(Canvas& c, const Rect& at, bool focused) const {
    const Theme& t = c.theme();
    const std::wstring_view all(text());
    if (all.empty() && !placeholder.empty()) c.text(placeholder, at, t.text3, Font::Body);
    // The first character that is shown: as far to the left as the caret still fits. A longer piece
    // is never narrower, so halving finds it with a dozen measurements, however long the text.
    const float room = at.w - 3;
    size_t first = 0, fits = line_.caret();
    if (c.textWidth(all.substr(0, fits), Font::Body) > room) {
        while (first < fits) {
            const size_t mid = first + (fits - first) / 2;
            if (c.textWidth(all.substr(mid, line_.caret() - mid), Font::Body) > room)
                first = mid + 1;
            else
                fits = mid;
        }
    }
    if (first > 0) first = std::min(placeAfter(all, first - 1), line_.caret());   // (not in the middle of a character)
    const std::wstring_view seen = all.substr(first);
    const float lh = Canvas::nominalLineHeight(Font::Body);
    c.pushClip(at);
    if (line_.allSelected() && focused)
        c.fill(Rect{at.x, at.cy() - lh / 2, std::min(at.w, c.textWidth(seen, Font::Body)), lh}, t.selection);
    if (!seen.empty())
        c.text(seen, Rect{at.x, at.y, 8000, at.h}, t.text, Font::Body, Align::Left, VAlign::Center, false);
    if (focused) {
        const float caretX = at.x + c.textWidth(seen.substr(0, line_.caret() - first), Font::Body);
        c.fill(Rect{c.snap(caretX), at.cy() - lh / 2 + 1, std::max(c.onePx(), 1.f), lh - 2}, t.text);
    }
    c.popClip();
}

bool TextBox::onMouseDown(const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    if (showClear && !text().empty() && clearRect().contains(e.pos)) {
        clearPressed_ = true;
        return true;
    }
    if (edit_) {
        ::SetFocus(edit_);
        const int len = GetWindowTextLengthW(edit_);
        SendMessageW(edit_, EM_SETSEL, (WPARAM)len, len);
    } else {
        line_.caretToEnd();
        invalidate();
    }
    return true;
}

void TextBox::onMouseUp(const MouseEvent& e) {
    const bool clear =
        std::exchange(clearPressed_, false) && e.button == MouseButton::Left && clearRect().contains(e.pos);
    if (clear) setText(L"", true);
}

HCURSOR TextBox::cursor(Point p) {
    if (showClear && !text().empty() && clearRect().contains(p)) return nullptr;
    return LoadCursorW(nullptr, IDC_IBEAM);
}

// ---------------------------------------------------------------- the text
void TextBox::notifyChanged() {
    invalidate();
    const std::wstring now = text();   // (the handler may set another one)
    fire(onChange, now);
}

void TextBox::setText(std::wstring_view t, bool notify) {
    line_.set(t);
    if (edit_) {
        settingText_ = true;
        SetWindowTextW(edit_, text().c_str());
        SendMessageW(edit_, EM_SETSEL, text().size(), (LPARAM)text().size());
        settingText_ = false;
    }
    if (notify)
        notifyChanged();
    else
        invalidate();
}

void TextBox::selectAll() {
    if (edit_) SendMessageW(edit_, EM_SETSEL, 0, -1);
    line_.selectAll();
    invalidate();
}

// What is in the box, and what it is for: its own name, or else the hint that stands in it while it
// is empty.
void TextBox::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = placeholder.empty() ? words::kTextBox : withoutAside(placeholder);
    out.help = placeholder;
    out.value = text();
}

void TextBox::setValue(const std::wstring& t) {
    if (!isEnabledInTree()) return;
    std::wstring line = t.substr(0, kMaxBoxText);
    std::replace_if(line.begin(), line.end(), [](wchar_t ch) { return ch < 0x20 || ch == 0x7F; }, L' ');   // (one line)
    setText(line, true);
}

// ---------------------------------------------------------------- keys
bool TextBox::onChar(wchar_t ch) {
    if (!selfEditing() || !enabled) return false;
    if (ch < 0x20 || ch == 0x7F) return false;   // control characters arrive as keys
    if (line_.insert(std::wstring_view(&ch, 1))) notifyChanged();
    return true;
}

bool TextBox::onKey(const KeyEvent& e) {
    if (!selfEditing() || !enabled) return false;
    const Watch watch(this);
    if (handleEditKey(e) || watch.gone()) return true;
    Window* w = window();
    if (w && e.mods.ctrl && !e.mods.alt) {
        switch (e.vk) {
            case 'A':
                line_.selectAll();
                invalidate();
                return true;
            case 'C':
            case 'X':
                // As everywhere, these are for what is selected - and what could not be copied is not cut.
                if (line_.allSelected() && setClipboardText(w->hwnd(), text()) && e.vk == 'X' && line_.insert({}))
                    notifyChanged();
                return true;
            case 'V':
                if (const std::wstring pasted = clipboardLine(w->hwnd(), kMaxBoxText);
                    !pasted.empty() && line_.insert(pasted))
                    notifyChanged();
                return true;
            default: break;
        }
    }
    switch (line_.key(e)) {
        case LineEditor::Did::Changed: notifyChanged(); return true;
        case LineEditor::Did::Moved: invalidate(); return true;
        default: return false;
    }
}

// Keys that mean something to the box or to what it lies in, whoever edits the text. False: an
// editing key.
bool TextBox::handleEditKey(const KeyEvent& e) {
    if (onKeyPreview) {
        const std::function<bool(const KeyEvent&)> preview = onKeyPreview;
        if (preview(e)) return true;
    }
    Window* w = window();
    auto passOn = [&] {
        return w && w->dispatchKeyFrom(parent(), e);
    };
    switch (e.vk) {
        case VK_RETURN:
            if (onSubmit)
                fire(onSubmit);
            else
                passOn();
            return true;
        case VK_ESCAPE:
            if (escClears && !text().empty())
                setText(L"", true);
            else if (onEscape)
                fire(onEscape);
            else
                passOn();
            return true;
        case VK_TAB:
        case VK_UP:
        case VK_DOWN:
        case VK_PRIOR:
        case VK_NEXT: return passOn();
        default: break;
    }
    if (e.vk >= VK_F1 && e.vk <= VK_F24) return passOn();
    if (e.mods.ctrl && !e.mods.alt) {
        switch (e.vk) {
            case 'A':
            case 'C':
            case 'V':
            case 'X':
            case 'Z':
            case 'Y':
            case VK_LEFT:
            case VK_RIGHT:
            case VK_BACK:
            case VK_DELETE:
            case VK_HOME:
            case VK_END:
            case VK_INSERT:
            case VK_CONTROL:
            case VK_SHIFT: return false;
            default: return passOn();
        }
    }
    return false;
}

// ---------------------------------------------------------------- the native control
void TextBox::ensureEdit() {
    Window* w = window();
    if (edit_ || selfEditing() || !w || !w->hwnd()) return;
    HWND edit = nullptr;
    {
        const ModernControls current;   // (which of Windows' text boxes it is, is settled while it is made)
        edit = CreateWindowExW(0, L"EDIT", text().c_str(), WS_CHILD | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 10, 10, w->hwnd(),
                               nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!edit) {
        editFailed_ = true;   // no window handle to be had: edit the text ourselves from now on
        line_.caretToEnd();
        invalidate();
        return;
    }
    // Plain window subclassing (user32 only; no common-controls helper needed). The procedure that
    // was there is kept per control: other software may have put its own in front of some of them.
    edit_ = edit;
    lastPx_ = RECT{};
    SetWindowLongPtrW(edit, GWLP_USERDATA, (LONG_PTR)this);
    editBase_ = (WNDPROC)SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)editProc);
    w->edits().add(edit, this);
    SendMessageW(edit, WM_SETFONT, (WPARAM)w->edits().font(w->scale()), FALSE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SendMessageW(edit, EM_SETLIMITTEXT, kMaxBoxText, 0);
}

void TextBox::dropEdit() {
    if (!edit_) return;
    const HWND edit = edit_;
    if (GetFocus() == edit) ::SetFocus(GetParent(edit));
    DestroyWindow(edit);
    if (edit_ == edit) editGone(edit);   // (normally done by its last message)
}

// The control is being destroyed, by us or with the window it lies in.
void TextBox::editGone(HWND hwnd) {
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == (LONG_PTR)editProc)
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)editBase_);
    edit_ = nullptr;
    if (Window* w = window()) w->edits().remove(this);
}

void TextBox::placeEdit(const RECT* textPx) {
    if (selfEditing()) {   // safe graphics began while there was a control
        dropEdit();
        return;
    }
    const bool had = edit_ != nullptr;
    if (textPx) ensureEdit();
    if (!edit_) return;
    if (!textPx) {
        if (!IsWindowVisible(edit_)) return;
        if (GetFocus() == edit_) ::SetFocus(GetParent(edit_));
        ShowWindow(edit_, SW_HIDE);
        return;
    }
    if (memcmp(textPx, &lastPx_, sizeof(RECT)) != 0) {
        lastPx_ = *textPx;
        SetWindowPos(edit_, nullptr, lastPx_.left, lastPx_.top, lastPx_.right - lastPx_.left,
                     lastPx_.bottom - lastPx_.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (!IsWindowVisible(edit_)) ShowWindow(edit_, SW_SHOWNA);
    if (!had && isFocused() && GetFocus() == GetParent(edit_)) {
        // The box was edited by us until now (safe graphics is over), and somebody is typing in it:
        // the control takes the keyboard over, with the caret where it was.
        const size_t caret = line_.caret();
        const bool all = line_.allSelected();
        ::SetFocus(edit_);
        SendMessageW(edit_, EM_SETSEL, all ? 0 : caret, all ? -1 : (LPARAM)caret);
    }
}

void TextBox::onRemoved() {
    if (Window* w = window()) w->edits().remove(this);
    if (!edit_) return;
    if (GetFocus() == edit_) ::SetFocus(GetParent(edit_));
    ShowWindow(edit_, SW_HIDE);
}

void TextBox::onAppearanceChanged() {
    Window* w = window();
    if (!edit_ || !w) return;
    SendMessageW(edit_, WM_SETFONT, (WPARAM)w->edits().font(w->scale()), TRUE);
    lastPx_ = RECT{};
    InvalidateRect(edit_, nullptr, TRUE);
}

void TextBox::onFocus(bool focused) {
    Window* w = window();
    if (!w) return;
    if (focused) {
        ensureEdit();
        if (edit_ && !selfEditing() && GetFocus() != edit_ && w->active()) ::SetFocus(edit_);
    } else if (edit_ && GetFocus() == edit_) {
        ::SetFocus(w->hwnd());
    }
    invalidate();
}

Color TextBox::editTextColor() {
    Window* w = window();
    return w ? w->theme().text : Color{};
}

Color TextBox::editBackColor() {
    Window* w = window();
    return w ? w->theme().raised : Color{};
}

void TextBox::editChanged() {
    if (settingText_ || !edit_) return;
    const std::wstring now = windowText(edit_);
    if (now == text()) return;
    line_.set(now);
    notifyChanged();
}

LRESULT CALLBACK TextBox::editProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<TextBox*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    // Windows calls this directly, not through the window's own procedure. A key handled here may
    // close the dialog this box sits in: the box must stay alive until this call has returned.
    const Window::DispatchScope scope(self->window());
    return guardedCall([&] { return self->editMessage(hwnd, msg, wp, lp); },
                       [&]() -> LRESULT {
                           // (or it would be asked for again at once)
                           if (msg == WM_PAINT) ValidateRect(hwnd, nullptr);
                           return 0;
                       });
}

LRESULT TextBox::editMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const WNDPROC baseProc = editBase_;
    auto base = [&] {
        return CallWindowProcW(baseProc, hwnd, msg, wp, lp);
    };
    switch (msg) {
        case WM_KEYDOWN: {
            const KeyEvent e{(UINT)wp,
                             Mods{GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_MENU) < 0},
                             (HIWORD(lp) & KF_REPEAT) != 0};
            if (handleEditKey(e)) return 0;
            return base();
        }
        case WM_SYSKEYDOWN:   // (F10 comes this way as well; with Shift it opens the control's own menu)
            if (wp == VK_F10 && GetKeyState(VK_SHIFT) >= 0 &&
                handleEditKey(KeyEvent{VK_F10, {}, (HIWORD(lp) & KF_REPEAT) != 0}))
                return 0;
            return base();
        case WM_CHAR:
            if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) return 0;
            if (wp == 0x7F) {   // Ctrl+Backspace
                deleteWordInEdit(hwnd);
                return 0;
            }
            if (wp == 0x01) {   // Ctrl+A, which the plain text box of Windows does not know
                SendMessageW(hwnd, EM_SETSEL, 0, -1);
                return 0;
            }
            return base();
        case WM_SETFOCUS: {
            const LRESULT r = base();
            if (Window* w = window()) {
                w->setFocus(this);
                // a dialog lies over the box: the keyboard is not for it now
                if (w->focus() != this) ::SetFocus(w->hwnd());
            }
            if (text().empty()) InvalidateRect(hwnd, nullptr, TRUE);   // the placeholder goes
            invalidate();
            return r;
        }
        case WM_KILLFOCUS: {
            const LRESULT r = base();
            if (text().empty()) InvalidateRect(hwnd, nullptr, TRUE);   // ... and comes back
            invalidate();
            return r;
        }
        case WM_PAINT: {
            const LRESULT r = base();
            if (text().empty() && !placeholder.empty() && GetFocus() != hwnd) paintPlaceholder(hwnd);
            return r;
        }
        case WM_NCDESTROY: editGone(hwnd); return base();
        default: return base();
    }
}

void TextBox::deleteWordInEdit(HWND hwnd) {
    DWORD from = 0, to = 0;
    SendMessageW(hwnd, EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
    if (from == to && from > 0) SendMessageW(hwnd, EM_SETSEL, wordStart(windowText(hwnd), from), from);
    SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)L"");
}

// The placeholder in the colours of the theme, over the empty control.
void TextBox::paintPlaceholder(HWND hwnd) {
    Window* w = window();
    const HDC dc = w ? GetDC(hwnd) : nullptr;
    if (!dc) return;
    const HGDIOBJ before = GetCurrentObject(dc, OBJ_FONT);
    const tw::ScopeExit release{[&] {
        SelectObject(dc, before);
        ReleaseDC(hwnd, dc);
    }};
    SelectObject(dc, w->edits().font(w->scale()));
    RECT rc{};
    GetClientRect(hwnd, &rc);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, w->theme().text3.colorref());
    DrawTextW(dc, placeholder.c_str(), (int)placeholder.size(), &rc,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

}   // namespace ui
