// Modal dialogs: a card over the darkened window, drawn as an overlay - and the ready-made ones for a
// message, a question and a line of text.
#pragma once

#include "ui/controls.h"
#include "ui/controls_words.h"

namespace ui {

// While it opens it has the keyboard itself, so that Enter and Esc answer it at once. Tab goes through
// what is in it and does not leave it; when it closes, the keyboard is back where it was (see
// Window::popOverlay).
class Dialog : public Widget, public Parts {
public:
    std::wstring title;
    float width = 440;
    float bodyHeight = 0;         // set by subclasses / builders
    bool dismissOnScrim = true;   // a click beside the card closes it

    Dialog() = default;
    // Adds a footer button. The dialog closes after the handler unless it returns false.
    Button* addButton(std::wstring text, Button::Style style, std::function<bool()> handler);
    // Closes the dialog; the first call counts, further ones do nothing. The dialog is destroyed
    // when the call from Windows that led here has returned (see Window::DispatchScope).
    void close();

    void layout() override;
    void paint(Canvas& c) override;
    bool onMouseDown(const MouseEvent& e) override;
    bool onKey(const KeyEvent& e) override;
    bool focusable() const override { return true; }
    bool tabStop() const override { return false; }
    Widget* hitTest(Point p) override;

    // What it says beside its controls, for those who cannot read it on the card: a dialog that draws
    // text of its own (paintBody) gives it here as well.
    virtual std::wstring bodyText() const { return {}; }
    Role role() const override { return Role::Dialog; }
    void describe(PartInfo& out) const override;
    void act(PartAction what) override;
    // Its one part is that text.
    Parts* parts() override { return this; }
    bool describePart(const Part& part, PartInfo& out) const override;
    int partCount(const Part& of) const override { return of.whole() && !bodyText().empty() ? 1 : 0; }
    Part partAt(const Part&, int) const override { return Part{kText}; }
    int indexOfPart(const Part& part) const override { return part.kind == kText && !bodyText().empty() ? 0 : -1; }
    Part partUnder(Point p) const override { return body_.contains(p) && !bodyText().empty() ? Part{kText} : Part{}; }
    void actOn(const Part&, PartAction) override {}

    // What Enter does; the dialog closes afterwards unless it returns false. Unset: Enter closes
    // the dialog, as Esc does. Neither listens to a key that is merely still held down: the Enter
    // that opened a dialog must not answer it as well.
    std::function<bool()> onEnter;
    // The same for Ctrl+Enter, for an answer that is not to be given by habit (see Care::Grave).
    // `carefulHint` is shown beside the buttons, so that the keys can be found.
    std::function<bool()> onCarefulEnter;
    std::wstring carefulHint;
    std::function<void()> onClosed;

protected:
    virtual void layoutBody(const Rect& /*body*/) {}
    virtual void paintBody(Canvas&, const Rect& /*body*/) {}
    float bodyWidth() const;   // of the space for the body, in the card as wide as it can be now
    Rect card_;
    Rect body_;

private:
    static constexpr int kText = 1;   // the kind of its part
    void answer(const std::function<bool()>& handler);

    std::vector<Button*> buttons_;
    bool closed_ = false;
};

// How much care the answer to a question takes.
enum class Care {
    None,   // an ordinary question: Enter says yes
    // It cannot be undone: the button is red. Enter still says yes - somebody who selects a hung program,
    // presses Delete and then Enter means it - but never the Enter that opened the question (see Dialog::onKey).
    Danger,
    // Windows itself may not survive it. Enter means Cancel, and only the button or Ctrl+Enter carries
    // it out; the dialog says so beside its buttons.
    Grave,
};

// Simple message / confirmation dialog.
void showMessage(Window& w, std::wstring title, std::wstring message);
void showConfirm(Window& w, std::wstring title, std::wstring message, std::wstring okText, Care care,
                 std::function<void()> onOk);
inline void showConfirm(Window& w, std::wstring title, std::wstring message, std::wstring okText, bool danger,
                        std::function<void()> onOk) {
    showConfirm(w, std::move(title), std::move(message), std::move(okText), danger ? Care::Danger : Care::None,
                std::move(onOk));
}

// Asks for one line of text, with an optional checkbox.
struct PromptParams {
    std::wstring title;
    std::wstring message;
    std::wstring initial;
    std::wstring okText = words::kOk;
    std::wstring checkboxText;   // empty: no checkbox
    // the text without blanks around it; never empty
    std::function<void(const std::wstring& text, bool checked)> onOk;
};
void showPrompt(Window& w, PromptParams params);
void showPrompt(Window& w, std::wstring title, std::wstring message, std::wstring initial, std::wstring okText,
                std::wstring checkboxText, std::function<void(const std::wstring&, bool)> onOk);

}   // namespace ui
