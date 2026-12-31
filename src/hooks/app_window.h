// What a script knows of the main window, and does to it, beyond what is public there: the one friend that
// the window and the readouts have in src/hooks.
#pragma once

#include "app/mainwindow.h"
#include "ui/canvas.h"

namespace app {

class Readouts;

namespace hooks {

class WindowAccess {
public:
    explicit WindowAccess(MainWindow& window) : win_(window) {}

    // ---- the window
    bool startTimer(UINT_PTR id, UINT ms) { return win_.startTimer(id, ms); }
    u64 samplesShown() const { return win_.samples_; }
    // Behind another program's window, as the last sample found it; it is then drawn less often.
    bool covered() const { return win_.covered_; }
    int timesBuilt(int page) const;   // once, unless that page has failed. 0: there is none
    // What the settings are, and what the installer sees at this moment.
    std::wstring describeOptions() const;

    // ---- the readout on the taskbar and the overlay
    std::wstring describeReadouts() const;
    void openReadoutMenu();   // what a right-click on the readout opens
    // The menu of the notification area icon, without showing it: made as a click there makes it, and the
    // two of its choices that put nothing on the screen carried out and taken back. Says how many items it has.
    std::wstring walkTrayMenu();
    void pressOverlayHotkey();
    // As if this much were free beside the taskbar's buttons; negative: what is.
    void setReadoutRoom(LONG pixels);
    const ui::Canvas* readoutPicture() const;   // null: there is none
    const ui::Canvas* overlayPicture() const;

private:
    MainWindow& win_;
};

// ---- the controls in a window (app_describe.cpp)
// The first control of a kind among those that can be seen that wanted(control) says yes to.
template <class Kind, class Wanted>
Kind* findShown(ui::Widget* root, const Wanted& wanted) {
    if (!root || !root->visible) return nullptr;
    if (auto* it = dynamic_cast<Kind*>(root); it && !it->bounds.empty() && wanted(*it)) return it;
    for (auto& child : root->children())
        if (Kind* found = findShown<Kind>(child.get(), wanted)) return found;
    return nullptr;
}

// Lines about what a page shows, for a script's log: made from what the controls on it say. Empty: there is
// nothing to say about this page.
std::wstring describeProcesses(ui::Widget* page);
std::wstring describeHistory(ui::Widget* page, const tw::ProcessHistory& history);

}   // namespace hooks
}   // namespace app
