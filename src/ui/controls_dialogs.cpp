#include "ui/controls_dialogs.h"

#include <cmath>

#include "ui/controls_words.h"

namespace ui {

namespace {
// Measures of the card, shared by laying it out and drawing it (DIPs).
constexpr float kMargin = 16;   // at least this much of the window is seen around it
constexpr float kPadX = 24;
constexpr float kHeader = 52, kFooter = 62;   // with a title, with buttons
constexpr float kBare = 20;                   // instead of either, without
constexpr float kTitleY = 14, kTitleH = 30;
constexpr float kButtonH = 30, kButtonMinW = 92, kButtonExtra = 12, kButtonGap = 8, kButtonRight = 20;
constexpr float kButtonUp = 46;   // from the lower edge of the card to the top of its buttons
constexpr float kRadius = 9;
}   // namespace

// ================================================================ Dialog
Button* Dialog::addButton(std::wstring text, Button::Style style, std::function<bool()> handler) {
    Button* b = add<Button>(std::move(text), (wchar_t)0, style);
    b->onClick = [this, handler = std::move(handler)] {
        answer(handler);
    };
    buttons_.push_back(b);
    return b;
}

// Runs what an answer stands for and closes the dialog, unless it is to stay open. (A dialog that
// its own handler closes, or covers with another one, is still alive here: see DispatchScope.)
void Dialog::answer(const std::function<bool()>& handler) {
    const std::function<bool()> run = handler;
    if (!run || run()) close();
}

void Dialog::close() {
    if (closed_) return;
    closed_ = true;
    const std::function<void()> closed = std::move(onClosed);
    if (Window* w = window()) w->popOverlay(this);
    if (closed) closed();
}

float Dialog::bodyWidth() const {
    return std::max(0.f, std::min(width, bounds.w - 2 * kMargin) - 2 * kPadX);
}

void Dialog::layout() {
    Window* w = window();
    const float header = title.empty() ? kBare : kHeader, footer = buttons_.empty() ? kBare : kFooter;
    const float cardW = bodyWidth() + 2 * kPadX;
    const float cardH = std::max(header + footer, std::min(header + bodyHeight + footer, bounds.h - 2 * kMargin));
    const float s = w ? w->scale() : 1.f;
    card_ = Rect{std::floor((bounds.x + (bounds.w - cardW) / 2) * s) / s,
                 std::floor((bounds.y + (bounds.h - cardH) / 2) * s) / s, cardW, cardH};
    body_ = Rect{card_.x + kPadX, card_.y + header, cardW - 2 * kPadX, cardH - header - footer};
    float x = card_.r() - kButtonRight;
    for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
        Button* b = *it;
        const float bw = w ? std::max(kButtonMinW, b->preferredWidth(w->canvas()) + kButtonExtra) : kButtonMinW;
        x -= bw;
        b->setBounds(Rect{x, card_.b() - kButtonUp, bw, kButtonH});
        x -= kButtonGap;
    }
    layoutBody(body_);
}

void Dialog::paint(Canvas& c) {
    const Theme& t = c.theme();
    c.fill(bounds, t.scrim);
    drawPopupBox(c, card_,
                 PopupLook{.radius = kRadius,
                           .fill = t.dark ? Color::hex(0x242424) : Color::hex(0xffffff),
                           .border = t.border,
                           .shadow = 0.20f,
                           .shadowDrop = 6,
                           .shadowSpread = 2});
    if (!title.empty())
        c.text(title, Rect{card_.x + kPadX, card_.y + kTitleY, card_.w - 2 * kPadX, kTitleH}, t.text, Font::Subtitle);
    paintBody(c, body_);
    if (!buttons_.empty()) {
        c.hline(card_.x + 1, card_.r() - 1, card_.b() - kFooter, t.hairline);
        const Rect first = buttons_.front()->bounds;
        if (!carefulHint.empty())
            c.text(carefulHint, Rect{card_.x + kPadX, first.y, first.x - card_.x - kPadX - kButtonGap, first.h},
                   t.text2, Font::Small);
    }
    paintChildren(c);
}

Widget* Dialog::hitTest(Point p) {
    Widget* h = Widget::hitTest(p);
    return h ? h : this;
}

bool Dialog::onMouseDown(const MouseEvent& e) {
    if (e.button == MouseButton::Left && dismissOnScrim && !card_.contains(e.pos)) close();
    return true;
}

bool Dialog::onKey(const KeyEvent& e) {
    if (e.vk != VK_ESCAPE && e.vk != VK_RETURN) return false;
    if (e.repeat) return true;
    if (e.vk == VK_ESCAPE)
        close();
    else if (onCarefulEnter && e.mods.ctrl && !e.mods.alt)
        answer(onCarefulEnter);
    else
        answer(onEnter);
    return true;
}

void Dialog::describe(PartInfo& out) const {
    Widget::describe(out);
    if (out.name.empty()) out.name = title.empty() ? words::kDialog : title;
    out.help = bodyText();
    if (!carefulHint.empty()) out.help += (out.help.empty() ? L"" : L"\n") + carefulHint;
    out.bounds = card_;
}

void Dialog::act(PartAction what) {
    if (what == PartAction::Close)
        close();
    else
        Widget::act(what);
}

bool Dialog::describePart(const Part& part, PartInfo& out) const {
    if (indexOfPart(part) < 0) return false;
    out.role = Role::Text;
    out.name = bodyText();
    out.bounds = body_;
    return true;
}

// ================================================================ ready-made dialogs
namespace {
// What other programs call their buttons (see Widget::scriptId).
constexpr wchar_t kConfirmId[] = L"confirm", kCancelId[] = L"cancel", kCloseId[] = L"close";

// A text of any length: what does not fit the window is scrolled to, with the wheel, the arrow and
// page keys or the bar, so that nothing has to be confirmed unread.
class MessageDialog : public Dialog {
public:
    std::wstring message;

    MessageDialog() {
        bar_ = add<ScrollBar>();
        bar_->onScroll = [this](double to) {
            scrollTo((float)to);
        };
        bar_->takesKeys = false;   // (the arrow keys scroll, wherever in the dialog the keyboard is)
    }

    std::wstring bodyText() const override { return message; }

    void layout() override {
        if (Window* w = window()) bodyHeight = w->canvas().textHeightWrapped(message, bodyWidth(), Font::Body) + kSlack;
        Dialog::layout();
    }

    void layoutBody(const Rect& body) override {
        contentH_ = bodyHeight;
        const bool scrolls = bodyHeight > body.h + 0.5f;
        bar_->setVisible(scrolls);
        if (scrolls) {   // the bar takes some of the width, which can make the text higher still
            if (Window* w = window())
                contentH_ = w->canvas().textHeightWrapped(message, textWidth(), Font::Body) + kSlack;
            bar_->setBounds(Rect{body.r() - ScrollBar::kThickness, body.y, ScrollBar::kThickness, body.h});
        }
        scrollTo(scroll_);
    }

    void paintBody(Canvas& c, const Rect& body) override {
        c.pushClip(body);
        c.textWrapped(message, Rect{body.x, body.y - scroll_, textWidth(), contentH_}, c.theme().text2, Font::Body);
        c.popClip();
    }

    bool onWheel(const MouseEvent&, float, float dy) override {
        Window* w = window();
        if (!w) return true;
        const WheelSteps& wheel = w->wheel();
        scrollTo(scroll_ - dy * (wheel.byPage ? page() : wheel.lines * Canvas::nominalLineHeight(Font::Body)));
        return true;
    }

    bool onKey(const KeyEvent& e) override {
        if (!bar_->visible) return Dialog::onKey(e);
        const float line = Canvas::nominalLineHeight(Font::Body);
        switch (e.vk) {
            case VK_UP: scrollTo(scroll_ - line); return true;
            case VK_DOWN: scrollTo(scroll_ + line); return true;
            case VK_PRIOR: scrollTo(scroll_ - page()); return true;
            case VK_NEXT: scrollTo(scroll_ + page()); return true;
            case VK_HOME: scrollTo(0); return true;
            case VK_END: scrollTo(contentH_); return true;
            default: return Dialog::onKey(e);
        }
    }

private:
    static constexpr float kSlack = 8;   // below the last line

    float textWidth() const { return body_.w - (bar_->visible ? ScrollBar::kThickness + 4 : 0.f); }
    float page() const { return body_.h * 0.9f; }
    void scrollTo(float to) {
        scroll_ = std::clamp(to, 0.f, std::max(0.f, contentH_ - body_.h));
        bar_->setRange(contentH_, body_.h, scroll_);
        invalidate();
    }

    ScrollBar* bar_ = nullptr;
    float contentH_ = 0, scroll_ = 0;
};

class PromptDialog : public Dialog {
public:
    std::wstring message;
    TextBox* box = nullptr;
    Checkbox* check = nullptr;

    PromptDialog() {
        box = add<TextBox>();
        box->showClear = false;
        box->escClears = false;   // Esc gives up the question, whatever has been typed
        dismissOnScrim = false;   // a click a little beside the card must not throw the text away
    }

    std::wstring bodyText() const override { return message; }

    void layout() override {
        messageH_ = 0;
        Window* w = window();
        if (w && !message.empty())
            messageH_ = w->canvas().textHeightWrapped(message, bodyWidth(), Font::Body) + kMessageGap;
        bodyHeight = messageH_ + controlsH();
        Dialog::layout();
    }

    void layoutBody(const Rect& body) override {
        // where room is short the text gives way, not the box
        messageH_ = std::clamp(body.h - controlsH(), 0.f, messageH_);
        box->setBounds(Rect{body.x, body.y + messageH_, body.w, kBoxH});
        if (check) check->setBounds(Rect{body.x, body.y + messageH_ + kBoxH + kMessageGap, body.w, kCheckH});
    }

    void paintBody(Canvas& c, const Rect& body) override {
        if (messageH_ > 0) c.textWrapped(message, Rect{body.x, body.y, body.w, messageH_}, c.theme().text2, Font::Body);
    }

private:
    static constexpr float kMessageGap = 10, kBoxH = 30, kCheckH = 22, kSlack = 4, kBelowBox = 2;
    float controlsH() const { return kBoxH + kBelowBox + (check ? kMessageGap + kCheckH + kBelowBox : kSlack); }

    float messageH_ = 0;
};
}   // namespace

void showMessage(Window& w, std::wstring title, std::wstring message) {
    auto d = std::make_unique<MessageDialog>();
    d->title = std::move(title);
    d->message = std::move(message);
    d->addButton(words::kOk, Button::Style::Accent, nullptr)->scriptId = kCloseId;
    w.pushOverlay(std::move(d));
}

void showConfirm(Window& w, std::wstring title, std::wstring message, std::wstring okText, Care care,
                 std::function<void()> onOk) {
    auto d = std::make_unique<MessageDialog>();
    d->title = std::move(title);
    d->message = std::move(message);
    d->addButton(words::kCancel, Button::Style::Standard, nullptr)->scriptId = kCancelId;
    const std::function<bool()> ok = [onOk = std::move(onOk)] {
        if (onOk) onOk();
        return true;
    };
    if (care == Care::Grave) {
        d->onCarefulEnter = ok;
        d->carefulHint = std::wstring(words::kEnterCancels) + words::kCarefulKey + okText;
    } else {
        d->onEnter = ok;
    }
    d->addButton(std::move(okText), care == Care::None ? Button::Style::Accent : Button::Style::Danger, ok)->scriptId =
        kConfirmId;
    w.pushOverlay(std::move(d));
}

void showPrompt(Window& w, PromptParams params) {
    auto d = std::make_unique<PromptDialog>();
    PromptDialog* raw = d.get();
    d->title = std::move(params.title);
    d->message = std::move(params.message);
    if (!params.checkboxText.empty()) d->check = d->add<Checkbox>(std::move(params.checkboxText));
    const std::function<bool()> ok = [raw, onOk = std::move(params.onOk)] {
        const std::wstring text = tw::trim(raw->box->text());
        if (text.empty()) return false;
        if (onOk) onOk(text, raw->check && raw->check->checked);
        return true;
    };
    d->addButton(words::kCancel, Button::Style::Standard, nullptr)->scriptId = kCancelId;
    Button* okButton = d->addButton(std::move(params.okText), Button::Style::Accent, ok);
    okButton->scriptId = kConfirmId;
    d->onEnter = ok;
    // Without a text there is nothing to say OK to, and the button shows it.
    d->box->onChange = [okButton](const std::wstring& text) {
        okButton->setEnabled(!tw::trim(text).empty());
    };
    d->box->accessName = d->title;   // (nothing beside the box says what is typed into it)
    d->box->setText(params.initial, true);
    w.pushOverlay(std::move(d));
    w.setFocus(raw->box);
    raw->box->selectAll();
}

void showPrompt(Window& w, std::wstring title, std::wstring message, std::wstring initial, std::wstring okText,
                std::wstring checkboxText, std::function<void(const std::wstring&, bool)> onOk) {
    PromptParams p;
    p.title = std::move(title);
    p.message = std::move(message);
    p.initial = std::move(initial);
    p.okText = std::move(okText);
    p.checkboxText = std::move(checkboxText);
    p.onOk = std::move(onOk);
    showPrompt(w, std::move(p));
}

}   // namespace ui
