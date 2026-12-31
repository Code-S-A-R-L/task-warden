#include "ui/widget_queue.h"

namespace ui {

UiQueue& UiQueue::get() {
    static UiQueue* const queue = new UiQueue;
    return *queue;
}

bool UiQueue::post(std::function<void()> fn) {
    std::lock_guard lk(mu_);
    if (!window_) return false;
    posted_.push_back(std::move(fn));
    if (!PostMessageW(window_, WM_APP_POST, 0, 0)) wakeLost_.store(true, std::memory_order_relaxed);
    return true;
}

void UiQueue::open(HWND window) {
    std::lock_guard lk(mu_);
    window_ = window;
}

void UiQueue::close() {
    std::deque<std::function<void()>> dropped;   // (destroyed after the lock is released: what they hold may post)
    std::lock_guard lk(mu_);
    window_ = nullptr;
    wakeLost_.store(false, std::memory_order_relaxed);
    dropped.swap(posted_);
}

void UiQueue::wakeAgain() {
    std::lock_guard lk(mu_);
    if (!window_ || posted_.empty() || PostMessageW(window_, WM_APP_POST, 0, 0))
        wakeLost_.store(false, std::memory_order_relaxed);
}

void UiQueue::run() {
    size_t waiting = 0;
    {
        std::lock_guard lk(mu_);
        waiting = posted_.size();
    }
    // One at a time from the queue itself: a function may run a message loop of its own (a menu),
    // and that loop then goes on with the next one, in the order in which they were posted. No more
    // than were waiting: functions that post further ones must not keep input out.
    for (; waiting > 0; --waiting) {
        std::function<void()> fn;
        {
            std::lock_guard lk(mu_);
            if (posted_.empty()) return;
            fn = std::move(posted_.front());
            posted_.pop_front();
        }
        try {
            fn();
        } catch (const std::bad_alloc&) {
            // Out of memory: what this one had to say is lost. The others were posted by somebody
            // else, who is waiting for them.
        }
    }
}

}   // namespace ui
