// Lower pane of the Processes page: everything about one process (Process Explorer's properties
// dialog and lower pane, as tabs): overview graphs, threads, modules, handles, connections,
// environment, security token, windows. What the tabs contain is in views/detail_tabs.h.
#pragma once

#include "core/process.h"
#include "ui/widget.h"

namespace app {

struct PageContext;   // views/page_context.h

class DetailPane : public ui::Widget {
public:
    explicit DetailPane(const PageContext& cx);
    ~DetailPane() override;

    // Shows a process of this sample; null: none.
    void show(const std::shared_ptr<const tw::Snapshot>& snap, const tw::ProcRow* p);
    // The next sample. It is the one the page shows, which need not be the newest there is.
    void onSnapshot(const std::shared_ptr<const tw::Snapshot>& snap);
    void selectTab(std::wstring_view name);
    std::function<void()> onClose;
    std::function<void(tw::u32 pid)> onNavigateToProcess;

    void layout() override;
    void paint(ui::Canvas& c) override;
    bool onKey(const ui::KeyEvent& e) override;
    void onRemoved() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}   // namespace app
