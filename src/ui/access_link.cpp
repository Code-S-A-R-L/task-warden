#include "ui/access_link.h"

#include "ui/access_element.h"

namespace ui {

namespace {
// How long a program that asks may be kept waiting. A window that takes longer is busy or hangs, and
// whoever asks is told so instead of hanging with it.
constexpr UINT kPatienceMs = 3000;
}   // namespace

AccessLink::AccessLink(Accessibility& owner, HWND window)
    : thread_(GetCurrentThreadId()), owner_(&owner), window_(window) {}

HRESULT AccessLink::run(Job job) {
    if (GetCurrentThreadId() == thread_) {   // in the middle of a call of our own to UI Automation
        if (!owner_) return (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
        job(*owner_);
        return S_OK;
    }
    const auto call = std::make_shared<Call>();
    call->job = std::move(job);
    HWND window = nullptr;
    {
        std::lock_guard lk(mu_);
        if (!window_) return (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
        waiting_.push_back(call);
        window = window_;
    }
    // (The question is not in the message: any program can send one, and all it brings about is that
    // what waits here is answered. Whichever message comes first answers all there are.)
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(window, WM_APP_ACCESS, 0, 0, SMTO_ABORTIFHUNG, kPatienceMs, &ignored);
    if (call->done.load(std::memory_order_acquire)) return S_OK;
    std::lock_guard lk(mu_);
    // (being answered at this very moment, it goes on by itself: it owns all it uses)
    std::erase(waiting_, call);
    return window_ ? (HRESULT)UIA_E_TIMEOUT : (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
}

void AccessLink::runWaiting() {
    for (;;) {
        std::shared_ptr<Call> call;
        {
            std::lock_guard lk(mu_);
            if (waiting_.empty()) return;
            call = std::move(waiting_.front());
            waiting_.pop_front();
        }
        if (!owner_) continue;
        try {
            call->job(*owner_);
            call->done.store(true, std::memory_order_release);
        } catch (const std::bad_alloc&) {
            // No memory for this answer: whoever waits for it is told that there is none. The others may fit.
        }
    }
}

void AccessLink::cut() {
    owner_ = nullptr;
    std::deque<std::shared_ptr<Call>> dropped;   // (destroyed after the lock is released)
    std::lock_guard lk(mu_);
    window_ = nullptr;
    dropped.swap(waiting_);
}

// ================================================================ the elements there are
void AccessLink::add(AccessElement* e) {
    std::lock_guard lk(mu_);
    elements_.insert(e);
}

void AccessLink::remove(AccessElement* e) {
    std::lock_guard lk(mu_);
    elements_.erase(e);
}

std::vector<AccessElement*> AccessLink::hold(const std::vector<u32>* widgets) {
    std::vector<AccessElement*> held;
    std::lock_guard lk(mu_);
    held.reserve(elements_.size());   // (or running out of memory half-way would leave some held for good)
    for (AccessElement* e : elements_) {
        if (widgets && std::find(widgets->begin(), widgets->end(), e->target().widget) == widgets->end()) continue;
        if (e->holdIfAlive()) held.push_back(e);   // (one that is being destroyed waits in remove() for this lock)
    }
    return held;
}

}   // namespace ui
