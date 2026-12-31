#include "views/list_page.h"

namespace app {

using namespace tw;
using namespace ui;

ListPage::ListPage(const PageContext& context) : Page(context) {
    grid_ = add<Grid>(gridHost(cx_));
    grid_->table->typeAhead = false;
    grid_->onChar = [this](wchar_t ch) {
        return typeToFilter(cx_, ch);
    };
}

ListPage::~ListPage() {
    *alive_ = false;
}

void ListPage::onFilter(const std::wstring& text) {
    filterText_ = text;
    grid_->setFilter(text);
    invalidate();
}

Widget* ListPage::defaultFocus() {
    return grid_->table;
}

void ListPage::onOptionsChanged() {
    grid_->layout();
    invalidate();
}

void ListPage::layout() {
    Rect r = bounds;
    r.takeTop(kToolbarHeight);
    barEnd_ = layoutToolbar(bar_);
    grid_->setBounds(r);
}

void ListPage::paint(Canvas& c) {
    const Theme& t = c.theme();
    paintToolbarBackground(c);
    paintToolbarSummary(c, *this, barEnd_, summary());
    paintBackground(c);
    paintChildren(c);
    c.hline(bounds.x, bounds.r(), bounds.y + kToolbarHeight - c.onePx(), t.hairline);
}

}   // namespace app
