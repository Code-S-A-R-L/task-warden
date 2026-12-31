#include "app/lane.h"

#include <objbase.h>

#include <condition_variable>
#include <deque>

#include "core/resilience_resources.h"
#include "ui/widget_window.h"

namespace app {

using namespace tw;

// ================================================================ failures
namespace {
std::atomic<void (*)(const char*)> g_failureHandler{nullptr};

// Runs `work` and lets nothing out of it. False: it threw.
template <class F>
bool contained(F&& work) noexcept {
    try {
        work();
        return true;
    } catch (const std::bad_alloc&) {   // out of memory: this piece of work is lost, the thread lives on
    } catch (const std::exception& e) {
        reportBackgroundFailure(e.what());
    } catch (...) {
        reportBackgroundFailure("unknown error");
    }
    return false;
}
}   // namespace

void setBackgroundFailureHandler(void (*handler)(const char* what)) {
    g_failureHandler.store(handler);
}

void reportBackgroundFailure(const char* what) noexcept {
    try {
        if (auto* handler = g_failureHandler.load()) handler(what);
    } catch (...) {   // telling somebody about a failure must not become one
    }
}

// ================================================================ Lane
struct Lane::State {
    struct Job {
        int slot = 0;
        std::function<void()> run;
        Finished finished;
    };
    std::mutex mu;
    std::condition_variable work, idle;
    std::deque<Job> jobs;
    const wchar_t* name = L"";
    Apartment apartment = Apartment::None;
    bool started = false, stop = false, exited = false;
};

Lane::Lane(const wchar_t* threadName, Apartment apartment) : st_(std::make_shared<State>()) {
    st_->name = threadName;
    st_->apartment = apartment;
}

Lane::~Lane() {
    shutdown(0);
}

void Lane::serve(const std::shared_ptr<State>& st) {
    SetThreadDescription(GetCurrentThread(), st->name);
    setThreadRole(ThreadRole::Background);   // (which also has it watched: see steppedBack)
    bool inApartment = false;
    contained([&] {
        inApartment = st->apartment == Apartment::Multithreaded && haveDll(L"ole32.dll") &&
                      SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE));
    });
    for (;;) {
        State::Job job;
        {
            std::unique_lock lk(st->mu);
            st->work.wait(lk, [&] { return st->stop || !st->jobs.empty(); });
            if (st->jobs.empty()) break;   // stopping, and nothing left to do
            job = std::move(st->jobs.front());
            st->jobs.pop_front();
        }
        const Outcome outcome = contained(job.run) ? Outcome::Done : Outcome::Failed;
        if (job.finished) contained([&] { job.finished(outcome); });
        heartbeat();
    }
    if (inApartment) CoUninitialize();
    {
        std::lock_guard lk(st->mu);
        st->exited = true;
    }
    st->idle.notify_all();
}

// Called with the lock held.
bool Lane::ensureThread(const std::shared_ptr<State>& st) {
    if (st->started) return true;
    try {
        std::thread([st] { serve(st); }).detach();
        st->started = true;
    } catch (const std::exception&) {   // no thread, or no memory for one: tried again with the next job
    }
    return st->started;
}

bool Lane::postLatest(int slot, std::function<void()> job, Finished finished) {
    const std::shared_ptr<State> st = st_;
    State::Job mine{slot, std::move(job), std::move(finished)};
    bool accepted = false, replaced = false;
    {
        std::lock_guard lk(st->mu);
        if (!st->stop && ensureThread(st)) {
            if (slot != 0) {
                for (State::Job& waiting : st->jobs) {
                    if (waiting.slot != slot) continue;
                    std::swap(waiting, mine);   // `mine` is now the one that will not run
                    accepted = replaced = true;
                    break;
                }
            }
            if (!accepted) {
                try {
                    st->jobs.push_back(std::move(mine));
                    accepted = true;
                } catch (const std::bad_alloc&) {   // (the queue could not grow: `mine` was not touched)
                }
            }
        }
    }
    if (accepted) st->work.notify_one();
    if ((replaced || !accepted) && mine.finished)
        contained([&] { mine.finished(replaced ? Outcome::Replaced : Outcome::Refused); });
    return accepted;
}

bool Lane::post(std::function<void()> job, Finished finished) {
    return postLatest(0, std::move(job), std::move(finished));
}

void Lane::shutdown(u32 timeoutMs) {
    std::unique_lock lk(st_->mu);
    st_->stop = true;
    st_->work.notify_all();
    if (st_->started && !st_->exited)
        st_->idle.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return st_->exited; });
}

// ================================================================ Workers
struct Workers::State {
    mutable std::mutex mu;
    std::condition_variable idle;
    int running = 0;
    std::atomic<bool> ending{false};

    void begun() {
        std::lock_guard lk(mu);
        ++running;
    }
    void over() {
        {
            std::lock_guard lk(mu);
            --running;
        }
        idle.notify_all();
    }
};

// A lane whose jobs count as work under way, from when they are handed in until it is known what has
// become of them.
class Workers::CountedLane final : public WorkLane {
public:
    CountedLane(std::shared_ptr<State> count, const wchar_t* threadName)
        : count_(std::move(count)), lane_(threadName) {}

    bool post(std::function<void()> job, Finished finished) override {
        return postLatest(0, std::move(job), std::move(finished));
    }
    bool postLatest(int slot, std::function<void()> job, Finished finished) override {
        Finished counted = [count = count_, finished = std::move(finished)](Outcome outcome) {
            const ScopeExit over{[&count] {
                count->over();
            }};
            if (finished) finished(outcome);
        };
        count_->begun();   // (nothing can fail from here on: the lane says what became of the job, whatever it was)
        return lane_.postLatest(slot, std::move(job), std::move(counted));
    }
    void shutdown(u32 timeoutMs) override { lane_.shutdown(timeoutMs); }

private:
    std::shared_ptr<State> count_;
    Lane lane_;
};

Workers::Workers() : st_(std::make_shared<State>()) {}
Workers::~Workers() = default;

bool Workers::run(std::function<void()> work) {
    st_->begun();
    try {
        std::thread([st = st_, work = std::move(work)]() mutable {
            setThreadRole(ThreadRole::Background);   // (which also has it watched: see steppedBack)
            contained(work);
            work = nullptr;   // what it holds goes before it counts as over
            st->over();
        }).detach();
        return true;
    } catch (const std::exception&) {   // no thread, or no memory for one
        st_->over();
        return false;
    }
}

std::unique_ptr<WorkLane> Workers::lane(const wchar_t* threadName) {
    return std::make_unique<CountedLane>(st_, threadName);
}

bool Workers::ending() const {
    return st_->ending.load(std::memory_order_relaxed);
}
void Workers::end() {
    st_->ending.store(true);
}

bool Workers::onWindowThread(std::function<void()> call) {
    return ui::Window::postMain(std::move(call));
}
void Workers::failed(const char* what) noexcept {
    reportBackgroundFailure(what);
}

int Workers::running() const {
    std::lock_guard lk(st_->mu);
    return st_->running;
}

bool Workers::waitIdle(u32 timeoutMs) {
    std::unique_lock lk(st_->mu);
    return st_->idle.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return st_->running == 0; });
}

}   // namespace app
