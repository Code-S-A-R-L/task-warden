// What worker threads hand to the UI thread: functions to be run in the main window's message loop.
//
// The queue belongs to the process, not to a window: a worker may post at any moment, also while
// the window is being destroyed or after it has gone, and must then find a queue that is still
// there (and be told that nobody will run what it posts). It is made once and never destroyed, so
// not even the end of the program takes it from under a thread.
#pragma once

#include <deque>

#include "core/common.h"

namespace ui {

constexpr UINT WM_APP_POST = WM_APP + 1;   // to the window that runs the queue: something was posted

class UiQueue {
public:
    static UiQueue& get();

    // Any thread. False: there is no window (yet, or any more); `fn` was dropped without being run.
    bool post(std::function<void()> fn);

    // The rest is for the UI thread.
    void open(HWND window);   // from now on `window` runs what is posted
    void close();             // ... and from now on nobody does: what has not been run is dropped
    void run();               // runs what was waiting when this was called (answer to WM_APP_POST)
    // Windows refused the message that announces a posted function (a message queue holds 10,000).
    // The window asks this with every message it gets, and has it sent again.
    bool wakeLost() const { return wakeLost_.load(std::memory_order_relaxed); }
    void wakeAgain();

private:
    UiQueue() = default;

    std::mutex mu_;
    std::deque<std::function<void()>> posted_;
    HWND window_ = nullptr;
    std::atomic<bool> wakeLost_{false};
};

}   // namespace ui
