// The numbers of the main window's private messages and timers, all in one place. The window belongs
// to the toolkit as well, which uses the numbers below the first ones here (its two messages are
// WM_APP_POST in ui/widget_queue.h and WM_APP_ACCESS in ui/access_link.h, its timers are in
// ui/widget_window.h).
#pragma once

#include "core/common.h"

namespace app {

// The toolkit keeps WM_APP up to here, and timers below kFirstAppTimer, for itself.
inline constexpr UINT kFirstAppMessage = WM_APP + 20;
inline constexpr UINT_PTR kFirstAppTimer = 100;
// Whoever attends to the window in a test (app/seams.h) has these for timers of its own.
inline constexpr UINT_PTR kFirstAttendantTimer = 200;

namespace msg {
enum : UINT {
    Snapshot = kFirstAppMessage,   // a sample is waiting (App::takeSample)
    Tray,                          // from the notification area icon
    Summon,                        // another copy was started and asks this one to come forward
};
}   // namespace msg

namespace timer {
enum : UINT_PTR {
    Save = kFirstAppTimer,
    Tick,
    Facts,
    Sample,   // a sample that was held back gets its turn (see MainWindow::onSampleReady)
    Watch,    // has another build been installed? is the trace still running?
};
}   // namespace timer

}   // namespace app
