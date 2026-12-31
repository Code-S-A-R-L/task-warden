#include "views/view_tasks.h"

namespace app {

using namespace tw;

namespace {
constexpr int kDeliveryAttempts = 40;
constexpr DWORD kDeliveryPauseMs = 250;
}   // namespace

// ================================================================ who waits
// Receivers of results that are still being worked on. Only the UI thread touches this: a worker
// has nothing but the number, so whatever a receiver refers to stays on this thread.
class Receivers {
public:
    u64 add(std::function<void(void*)> receiver) {
        const u64 ticket = ++last_;
        waiting_.emplace(ticket, std::move(receiver));
        return ticket;
    }
    void forget(u64 ticket) { waiting_.erase(ticket); }
    void receive(u64 ticket, void* result) {
        const auto it = waiting_.find(ticket);
        if (it == waiting_.end()) return;
        const std::function<void(void*)> receiver = std::move(it->second);
        waiting_.erase(it);   // first: the receiver may ask for the next thing at once
        receiver(result);
    }

private:
    u64 last_ = 0;
    std::unordered_map<u64, std::function<void(void*)>> waiting_;
};

void Reply::receive(void* result) const {
    // (else the program has let go of all of them)
    if (const auto here = receivers.lock()) here->receive(ticket, result);
}

void Reply::forget() const {
    if (const auto here = receivers.lock()) here->forget(ticket);
}

void Reply::failed() const {
    try {
        // (there is no window any more: nobody is waiting)
        if (!executor->onWindowThread([to = *this] { to.receive(nullptr); })) forget();
    } catch (const std::bad_alloc&) {
        // (Not called from here instead: whoever started the work has not noted down yet that it waits.)
        forget();
        throw;
    }
}

void Reply::deliver(std::shared_ptr<void> result) const noexcept {
    for (int attempt = 0; attempt < kDeliveryAttempts; ++attempt) {
        try {
            executor->onWindowThread([to = *this, result] { to.receive(result.get()); });
            return;   // (also when there is no window any more: nobody is waiting then)
        } catch (...) {
            // Out of memory. The receiver is showing "loading" meanwhile, so keep trying for a
            // while: memory comes back when something ends.
        }
        if (executor->ending()) return;
        Sleep(kDeliveryPauseMs);
    }
}

// ================================================================ Background
Background::Background(std::shared_ptr<Executor> executor)
    : executor_(std::move(executor)), receivers_(std::make_shared<Receivers>()) {}

Reply Background::expect(std::function<void(void*)> receive) {
    return Reply{executor_, receivers_, receivers_->add(std::move(receive))};
}

// ================================================================ menus
namespace {
void guardActions(ui::MenuItem& item, const std::shared_ptr<bool>& alive) {
    if (item.action) item.action = whileAlive(alive, std::move(item.action));
    for (ui::MenuItem& below : item.sub)
        guardActions(below, alive);
}
}   // namespace

void popupWhileAlive(const std::shared_ptr<bool>& alive, ui::Menu& menu, ui::Window& w, ui::Point at) {
    guardActions(menu.root, alive);
    menu.popup(w, at);
}

// ================================================================ LatestTask
LatestTask::LatestTask() : st_(std::make_shared<State>()) {}

LatestTask::~LatestTask() {
    cancel();
}

u64 LatestTask::begin() {
    reply_.forget();
    const u64 id = ++requests_;
    st_->wanted.store(id);   // what runs or waits is stale from here on
    return id;
}

LatestTask::Stop LatestTask::stopFor(std::shared_ptr<State> st, std::shared_ptr<Executor> executor, u64 id) {
    return [st = std::move(st), executor = std::move(executor), id] {
        return st->wanted.load(std::memory_order_relaxed) != id || executor->ending();
    };
}

void LatestTask::cancel() {
    reply_.forget();
    st_->wanted.store(0);
    std::function<void()> dropped;   // (destroyed after the lock is released)
    {
        std::lock_guard lk(st_->mu);
        dropped.swap(st_->next);
        ++st_->submitted;
    }
    st_->changed.notify_all();
}

// True: the request is with a worker, or will be when the one that is running has given up.
bool LatestTask::submit(u32 delayMs, std::function<void()> job) {
    {
        std::lock_guard lk(st_->mu);
        st_->next.swap(job);
        st_->delayMs = delayMs;
        ++st_->submitted;
        if (st_->running) {
            st_->changed.notify_all();
            return true;
        }
        st_->running = true;
    }
    bool started = false;
    try {
        started = reply_.executor->run([st = st_] { drain(st); });
    } catch (const std::bad_alloc&) {}
    if (!started) {
        std::lock_guard lk(st_->mu);
        st_->running = false;
        st_->next = nullptr;
    }
    return started;
}

// The worker: carries out requests until none is left.
void LatestTask::drain(const std::shared_ptr<State>& st) {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lk(st->mu);
            // Each request that comes during the wait takes the place of the one before it, with a
            // wait of its own: only the last of a quick series is carried out.
            while (st->next && st->delayMs) {
                const auto wait = std::chrono::milliseconds(std::exchange(st->delayMs, 0u));
                const u64 seen = st->submitted;
                st->changed.wait_for(lk, wait, [&] { return st->submitted != seen; });
            }
            if (!st->next) {
                st->running = false;
                return;
            }
            job.swap(st->next);
        }
        job();
    }
}

}   // namespace app
