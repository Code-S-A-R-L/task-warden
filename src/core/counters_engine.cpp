#include "core/counters_engine.h"

#include <chrono>
#include <limits>

#include "core/resilience.h"

namespace tw {

namespace {
using Clock = std::chrono::steady_clock;
}

struct CounterEngine::State {
    explicit State(Callbacks c) : callbacks(std::move(c)) {}
    const Callbacks callbacks;

    struct Command {
        bool add = false;
        CounterId id = 0;
        std::wstring path;
    };
    std::mutex mu;   // for everything below
    std::condition_variable wake, ended;
    std::deque<Command> commands;
    int intervalMs = 1000;
    bool running = false;   // the thread has been started and not told to end
    bool alive = false;     // the thread exists
};

CounterEngine::CounterEngine(Callbacks callbacks) : state_(std::make_shared<State>(std::move(callbacks))) {}

bool CounterEngine::start() {
    std::lock_guard lk(state_->mu);
    if (state_->alive) return state_->running;
    state_->running = state_->alive = true;
    try {
        // (Detached: it holds the state, and stop() waits for it by way of that.)
        std::thread([st = state_] {
            try {
                serve(st);
            } catch (const std::bad_alloc&) {   // not even enough memory to begin: start() can be tried again
            }
        }).detach();
    } catch (const std::exception&) {   // no thread, or no memory for one
        state_->running = state_->alive = false;
    }
    return state_->alive;
}

void CounterEngine::stop(u32 waitMs) {
    std::unique_lock lk(state_->mu);
    state_->running = false;
    state_->wake.notify_all();
    state_->ended.wait_for(lk, std::chrono::milliseconds(waitMs), [&] { return !state_->alive; });
}

void CounterEngine::add(CounterId id, const std::wstring& path) {
    std::lock_guard lk(state_->mu);
    state_->commands.push_back(State::Command{true, id, path});
    state_->wake.notify_all();
}

void CounterEngine::remove(CounterId id) {
    std::lock_guard lk(state_->mu);
    state_->commands.push_back(State::Command{false, id, {}});
    state_->wake.notify_all();
}

void CounterEngine::setInterval(int ms) {
    std::lock_guard lk(state_->mu);
    state_->intervalMs = ms <= 0 ? 0 : std::max(kFastestMs, ms);
    state_->wake.notify_all();
}

int CounterEngine::interval() const {
    std::lock_guard lk(state_->mu);
    return state_->intervalMs;
}

void CounterEngine::serve(const std::shared_ptr<State>& st) {
    SetThreadDescription(GetCurrentThread(), L"" TW_PRODUCT_NAME L" counters");
    ScopeExit atEnd{[&] {
        std::lock_guard lk(st->mu);
        st->alive = false;
        st->ended.notify_all();
    }};
    setThreadRole(ThreadRole::Background);
    CounterSet set;
    std::unordered_map<CounterId, int> ids;   // -> the number in the set
    std::optional<Clock::time_point> last;    // when the latest sample was due

    auto obey = [&](const State::Command& c) {
        if (!c.add) {
            if (auto it = ids.find(c.id); it != ids.end()) {
                set.remove(it->second);
                ids.erase(it);
            }
            return;
        }
        Added a;
        a.id = c.id;
        pdhParsePath(c.path, a.object, a.instance, a.counter);
        const int number = set.add(c.path, &a.error);
        if (number >= 0)
            ids[c.id] = number;
        else if (a.error.empty())
            a.error = L"The counter could not be added";
        st->callbacks.onAdded(std::move(a));
    };

    for (;;) {
        heartbeat();
        std::deque<State::Command> commands;
        bool due = false;
        double interval = 0;
        {
            std::unique_lock lk(st->mu);
            while (st->running && st->commands.empty()) {
                if (st->intervalMs == 0) {   // paused
                    st->wake.wait(lk);
                    continue;
                }
                const auto next = last ? *last + std::chrono::milliseconds(st->intervalMs) : Clock::now();
                const auto now = Clock::now();
                if (now >= next) {
                    // On time, keep the rhythm; after a delay (a slow provider, a pause) begin a new one.
                    last = now - next < std::chrono::milliseconds(st->intervalMs) ? next : now;
                    interval = st->intervalMs / 1000.0;
                    due = true;
                    break;
                }
                st->wake.wait_until(lk, next);
            }
            if (!st->running) return;
            commands.swap(st->commands);
        }
        // Out of memory: this one counter, or this one sample, is given up; the thread carries on.
        for (const State::Command& c : commands) {
            try {
                obey(c);
            } catch (const std::bad_alloc&) {
                try {
                    if (c.add) st->callbacks.onAdded(Added{c.id, {}, {}, {}, L"Windows is out of memory"});
                } catch (const std::bad_alloc&) {}
            }
        }
        if (!due || ids.empty()) continue;
        try {
            Sample s;
            set.collect();   // (a counter that could not be read says so itself, below)
            s.at = monotonicSeconds();
            s.time = nowFileTime();
            s.interval = interval;
            s.measured = set.interval();
            s.values.reserve(ids.size());
            for (auto& [id, number] : ids) {
                const CounterSet::Reading r = set.read(number);
                s.values.emplace_back(id, r.valid ? r.value : std::numeric_limits<double>::quiet_NaN());
                if (r.dead()) s.silent.emplace_back(id, r.why.text());
            }
            st->callbacks.onSample(std::move(s));
        } catch (const std::bad_alloc&) {}
    }
}

}   // namespace tw
