// Controls that belong to the Processes page alone: the window finder in its toolbar, and the dialog
// that chooses the processors a program may use.
#pragma once

#include "ui/controls.h"
#include "views/proc_actions.h"

namespace app {

// Press this button, drag onto any window and release: tells which process owns that window. Esc,
// or anything else that takes the mouse away, ends the search without a result.
class FinderButton : public ui::Button {
public:
    FinderButton();
    std::function<void(u32 pid)> onPick;

    bool onMouseDown(const ui::MouseEvent& e) override;
    void onMouseUp(const ui::MouseEvent& e) override;
    void onCaptureLost() override;
    HCURSOR cursor(ui::Point) override;
    // Pressed without a mouse it cannot do what it is for, and says so.
    void press() override;
    void describe(ui::PartInfo& out) const override;

private:
    void stopSearching();
    bool searching_ = false;
};

// Opens the dialog for a process, once its present setting has been read.
void requestAffinityDialog(const PageContext& cx, const ActionTarget& target);

}   // namespace app
