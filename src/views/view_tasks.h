// Work done away from the UI thread: anything that asks another process or a component of Windows for
// something may take seconds, or for ever. Every page and pane, and the window itself, use what is in here.
//
// What holds for all of it:
//   - What runs on the worker gets values only, never a widget. The function that receives the result
//     stays behind on the UI thread, and the worker knows it by a number.
//   - The receiver always hears of the end, as long as there is a window: with a pointer to the
//     result, or with a null pointer when there is none - the work ran out of memory or failed
//     otherwise, or Windows had no thread to give. (kNoMeans is what to say in that case.)
//   - It is called from the message loop, never from inside the call that started the work. So a page
//     notes down that it is waiting after that call has returned; when the call throws
//     std::bad_alloc instead, nothing has been started and nobody will be told.
#pragma once

#include <condition_variable>
#include <exception>
#include <new>

#include "ui/widget_menu.h"
#include "views/executor.h"

namespace app {

using tw::u32;
using tw::u64;

inline constexpr const wchar_t* kNoMeans = L"Windows has no memory or threads to spare for this at the moment";

// ---------------------------------------------------------------- the parts the templates share
class Receivers;   // those who wait for a result (view_tasks.cpp)

// Where one result is awaited. The worker holds a copy. It leads to the receiver, which stays where it
// is: nothing a receiver refers to is ever touched, or let go of, on another thread.
struct Reply {
    std::shared_ptr<Executor> executor;
    std::weak_ptr<Receivers> receivers;
    u64 ticket = 0;   // 0: nobody waits

    // A worker: hands over the result. A null result says that the work could not be done. Survives a
    // shortage of memory (it tries again for a while).
    void deliver(std::shared_ptr<void> result) const noexcept;
    // UI thread: the work was never started. The receiver is called with a null result, a little later.
    // Throws std::bad_alloc when not even that can be arranged; the receiver is then forgotten.
    void failed() const;
    // UI thread: the result is no longer wanted, whether it is still on its way or not.
    void forget() const;

private:
    void receive(void* result) const;
};

// What `work` returns, in memory of its own; null when it, or that memory, could not be had.
template <class Work>
auto resultOf(Executor& executor, Work& work) noexcept {
    using Result = std::decay_t<decltype(work())>;
    std::shared_ptr<Result> result;
    try {
        result = std::make_shared<Result>(work());
    } catch (const std::bad_alloc&) {   // (the receiver is told by the missing result)
    } catch (const std::exception& e) {
        executor.failed(e.what());
    } catch (...) {
        executor.failed("unknown error");
    }
    return result;
}

// Something for a widget to do later, when it may be gone: `alive` is its token (set to false when it
// is taken out of the window, see ui::Widget::onRemoved), and `act` is then not called. Not only for
// results: a question or a menu that a page has opened is still there when a page that failed has
// been replaced by a new one.
template <class Act>
auto whileAlive(const std::shared_ptr<bool>& alive, Act act) {
    return [token = std::weak_ptr<bool>(alive), act = std::move(act)](auto&&... with) mutable {
        const auto live = token.lock();
        if (live && *live) act(std::forward<decltype(with)>(with)...);
    };
}
// Shows a menu whose items act on the widget with this token.
void popupWhileAlive(const std::shared_ptr<bool>& alive, ui::Menu& menu, ui::Window& w, ui::Point at);

// ---------------------------------------------------------------- one piece of work
// The way to run something in the background and come back with the result. There is one of these in the
// program (PageContext::work). All members are for the UI thread, except executor().
class Background {
public:
    explicit Background(std::shared_ptr<Executor> executor);

    // For work that takes long: it holds a copy, and asks ending() from time to time.
    const std::shared_ptr<Executor>& executor() const { return executor_; }
    // A lane of one's own, for work that comes again and again: one thread for all of it.
    std::unique_ptr<WorkLane> lane(const wchar_t* threadName) { return executor_->lane(threadName); }

    // Runs `work` on a thread of its own and gives `done` a pointer to what it returned (null: there is
    // no result) on the UI thread.
    template <class Work, class Done>
    void run(Work work, Done done) {
        runBy([this](std::function<void()> body) { return executor_->run(std::move(body)); }, std::move(work),
              std::move(done));
    }
    // The same for a widget: see whileAlive.
    template <class Work, class Done>
    void run(const std::shared_ptr<bool>& alive, Work work, Done done) {
        run(std::move(work), whileAlive(alive, std::move(done)));
    }
    // The same on the widget's own lane.
    template <class Work, class Done>
    void run(WorkLane& lane, const std::shared_ptr<bool>& alive, Work work, Done done) {
        runBy([&lane](std::function<void()> body) { return lane.post(std::move(body)); }, std::move(work),
              whileAlive(alive, std::move(done)));
    }

    // For what is built on this: notes down who waits for a result.
    Reply expect(std::function<void(void*)> receive);

private:
    // Hands `work` to `start`, which returns false when it has no thread for it, and has `done` wait for
    // the result.
    template <class Start, class Work, class Done>
    void runBy(Start start, Work work, Done done) {
        using Result = std::decay_t<decltype(work())>;
        const Reply to = expect([done = std::move(done)](void* r) mutable { done(static_cast<Result*>(r)); });
        bool started = false;
        try {
            started = start([to, work = std::move(work)]() mutable { to.deliver(resultOf(*to.executor, work)); });
        } catch (const std::bad_alloc&) {}
        if (!started) to.failed();
    }

    std::shared_ptr<Executor> executor_;
    std::shared_ptr<Receivers> receivers_;
};

// ---------------------------------------------------------------- one at a time, the latest wins
// A kind of work of which only the latest request matters: reading the handles of the process that
// is selected, say. At most one such piece of work runs at a time. A new request tells the one
// that is running to stop, takes the place of one that is still waiting, and starts when the way
// is free. With a delay, a request first waits for that long to see whether another one follows:
// going through a list with the arrow keys reads only the process where the keys come to rest.
// All members are for the UI thread.
class LatestTask {
public:
    // Asked by the work from time to time: true means give up, nobody wants the result any more.
    using Stop = std::function<bool()>;

    LatestTask();
    ~LatestTask();
    LatestTask(const LatestTask&) = delete;
    LatestTask& operator=(const LatestTask&) = delete;

    // `work` is called with a Stop on the worker; `done` with a pointer to its result (null: there
    // is none) on the UI thread - unless something else was asked for, or this was cancelled, in
    // the meantime.
    template <class Work, class Done>
    void start(Background& by, u32 delayMs, Work work, Done done) {
        using Result = std::decay_t<decltype(work(std::declval<const Stop&>()))>;
        const u64 id = begin();
        try {
            reply_ = by.expect([st = st_, done = std::move(done)](void* r) mutable {
                st->wanted.store(0);
                done(static_cast<Result*>(r));
            });
            bool submitted = false;
            try {
                submitted = submit(
                    delayMs, [to = reply_, stop = stopFor(st_, by.executor(), id), work = std::move(work)]() mutable {
                        auto bound = [&] {
                            return work(stop);
                        };
                        to.deliver(resultOf(*to.executor, bound));
                    });
            } catch (const std::bad_alloc&) {}
            if (!submitted) reply_.failed();
        } catch (const std::bad_alloc&) {
            cancel();   // nothing is under way: busy() must not say so for ever
            throw;
        }
    }
    void cancel();
    bool busy() const { return st_->wanted.load() != 0; }   // a result is still to come

private:
    struct State {
        std::atomic<u64> wanted{0};   // the request whose result is wanted; 0: none
        std::mutex mu;                // guards what follows
        std::condition_variable changed;
        std::function<void()> next;   // the request that waits
        u32 delayMs = 0;              // how long it still waits for a later one
        u64 submitted = 0;            // counts requests and cancellations
        bool running = false;         // there is a worker
    };
    u64 begin();   // makes a new request the wanted one, and forgets the one before
    static Stop stopFor(std::shared_ptr<State> st, std::shared_ptr<Executor> executor, u64 id);
    bool submit(u32 delayMs, std::function<void()> job);
    static void drain(const std::shared_ptr<State>& st);
    Reply reply_;                 // where the result of the latest request is expected
    u64 requests_ = 0;            // how many there have been: each has its number
    std::shared_ptr<State> st_;   // shared with the worker, which may outlive this object
};

}   // namespace app
