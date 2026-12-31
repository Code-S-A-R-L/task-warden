// What a page is: a widget that takes the whole of the window beside the navigation rail, and what the
// main window calls on it.
#pragma once

#include "ui/widget_window.h"

namespace tw {
struct Snapshot;
}

namespace app {

struct PageContext;   // views/page_context.h

class Page : public ui::Widget {
public:
    virtual const wchar_t* name() const = 0;   // navigation label
    virtual wchar_t glyph() const = 0;         // navigation icon
    // A new sample, also while another page is shown. Not every sample comes here: none while the
    // window cannot be seen (unless the page asks for them) or Ctrl holds the lists still, and only
    // some while it is behind another window. A page that keeps the sample keeps the pointer.
    virtual void onSnapshot(const std::shared_ptr<const tw::Snapshot>&) {}
    // still call onSnapshot when the window is hidden/minimized
    virtual bool wantsSnapshotsWhileHidden() const { return false; }
    virtual void onShown() {}
    virtual void onHidden() {}
    virtual void onFilter(const std::wstring&) {}   // text typed into the global search box
    virtual std::wstring filterPlaceholder() const { return L"Filter"; }
    virtual std::wstring filterText() const { return {}; }
    // why the page does not understand that text, for a person to read; empty: it does
    virtual std::wstring filterProblem() const { return {}; }
    virtual bool onCommand(const ui::KeyEvent&) { return false; }   // page-level accelerators
    virtual void onOptionsChanged() {}
    // ~4 times a second while this is the current page and the window can be seen (or the page wants
    // snapshots while it is hidden).
    virtual void onTick() {}
    virtual void saveState() {}
    virtual ui::Widget* defaultFocus() { return nullptr; }

    float reserveRight = 0;   // width at the right of the page toolbar kept free for global controls
    static constexpr float kToolbarHeight = 48.f;

protected:
    explicit Page(const PageContext& context) : cx_(context) {}

    void paintToolbarBackground(ui::Canvas& c);
    // Lays toolbar widgets out left to right in the page's toolbar row. When they would run under
    // the global controls they are asked to do with less, one step after the other (see
    // ui::Widget::ShrinkStep); what still finds no room is not shown. Returns the x coordinate after
    // the last visible widget.
    float layoutToolbar(const std::vector<ui::Widget*>& items);

    const PageContext& cx_;   // everything around the page
};

}   // namespace app
