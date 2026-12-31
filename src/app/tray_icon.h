// The icon in the notification area: a small CPU meter with a tooltip.
//
// It lives in Explorer, which may be hung, gone or just restarting. So every call about it is made on
// a thread of its own, never on the window's, and whether the icon is really there is known only from
// what Explorer answered last.
#pragma once

#include "app/lane.h"
#include "app/messages.h"
#include "ui/base.h"

#include <shellapi.h>

namespace app {

class TrayIcon {
public:
    static constexpr UINT kCallbackMessage = msg::Tray;   // what Explorer sends the window about the icon

    struct Reading {
        bool known = false;   // there is a sample; until then the meter is empty
        float cpuPct = 0, memPct = 0;
        bool paused = false;
    };
    enum class Event { None, Select, Menu };   // Select: a click, or Enter on the icon

    // `window` receives kCallbackMessage. Before this nothing is shown.
    void attach(HWND window) { window_ = window; }
    // Shows the icon, or brings it up to date. Costs nothing when nothing about it has changed.
    void show(const Reading& r);
    // Takes it away, also when it is still on its way to Explorer.
    void remove();
    // The same at the end of the program: waits up to `waitMs` for Explorer to have done it, and shows
    // nothing any more. (An icon that is left behind goes when the pointer passes over it.)
    void removeForGood(tw::u32 waitMs);
    // Explorer has started again: whatever it showed is gone.
    void explorerRestarted();

    bool added() const { return shared_->added.load(); }   // Explorer took the icon the last time it was asked
    // Can a window that is hidden be brought back with it? Only if it is there, and the taskbar too.
    bool canBringBack() const;

    // What a kCallbackMessage means. `at`: where a menu belongs, in screen pixels.
    Event interpret(WPARAM wp, LPARAM lp, POINT& at);

private:
    // Shared with the jobs on the lane.
    struct Shared {
        std::atomic<bool> added{false};
        // the callback comes in the form that says where on the screen (NOTIFYICON_VERSION_4)
        std::atomic<bool> anchored{false};
        std::shared_ptr<HICON__> shown;   // lane thread only: keeps the picture Explorer is displaying alive
    };
    struct Look {         // what the picture depends on
        int level = -1;   // CPU load, in steps
        bool paused = false;
        int size = 0;   // pixels
        bool operator==(const Look&) const = default;
    };
    NOTIFYICONDATAW describe() const;

    HWND window_ = nullptr;
    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    std::shared_ptr<HICON__> picture_;
    Look look_;
    std::wstring tip_;
    double sentAt_ = 0, hoveredAt_ = 0, selectedAt_ = 0;   // monotonicSeconds()
    Reading last_;
    Lane lane_{L"" TW_PRODUCT_NAME L" notification area"};
};

}   // namespace app
