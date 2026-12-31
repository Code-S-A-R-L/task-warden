// Base for pages that are a toolbar plus one grid (services, startup items, connections, ...).
#pragma once

#include "views/grid.h"
#include "views/page_parts.h"

namespace app {

class ListPage : public Page {
public:
    explicit ListPage(const PageContext& context);
    ~ListPage() override;

    void onFilter(const std::wstring& text) override;
    std::wstring filterText() const override { return filterText_; }
    ui::Widget* defaultFocus() override;
    void onOptionsChanged() override;
    void layout() override;
    void paint(ui::Canvas& c) override;
    // The page has been taken out of the window: what is still being worked on for it finds nobody.
    void onRemoved() override { *alive_ = false; }

protected:
    // Adds a widget to the page toolbar (laid out left to right at its preferred width).
    template <class T, class... A>
    T* tool(A&&... a) {
        T* w = add<T>(std::forward<A>(a)...);
        bar_.push_back(w);
        return w;
    }
    virtual std::wstring summary() const { return {}; }   // text shown after the toolbar widgets
    virtual void paintBackground(ui::Canvas&) {}          // drawn before the child widgets

    Grid* grid_ = nullptr;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<ui::Widget*> bar_;
    std::wstring filterText_;
    float barEnd_ = 0;
};

}   // namespace app
