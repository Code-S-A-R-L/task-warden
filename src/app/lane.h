// Threads for work that must not run on the window's thread: a Lane does one job after the other, a
// Workers gives each piece of work a thread of its own.
//
// What both keep to: the calling thread never does the work itself unless it asked for that, a
// piece of work that fails takes neither the thread nor the program with it, and whoever handed the
// work in can learn what became of it.
#pragma once

#include "views/executor.h"

namespace app {

// Work on another thread threw something other than "out of memory" (which every caller survives in
// silence). The program sets one function that is told, on the thread it happened on; without one
// the failure is dropped.
void setBackgroundFailureHandler(void (*handler)(const char* what));
void reportBackgroundFailure(const char* what) noexcept;

// A background thread for work that goes through a Windows component (Explorer, UI Automation, a
// disk) and may therefore block for as long as that component likes. The jobs run one after the
// other, so a lane is for one kind of work: whatever shares a lane waits for whatever is stuck in
// it. The thread exists once there is something for it to do.
class Lane final : public WorkLane {
public:
    // Multithreaded: the thread enters COM's multithreaded apartment before its first job.
    enum class Apartment { None, Multithreaded };

    explicit Lane(const wchar_t* threadName, Apartment apartment = Apartment::None);
    ~Lane() override;
    Lane(const Lane&) = delete;
    Lane& operator=(const Lane&) = delete;

    // False: refused (see Outcome). The job is then not run at all.
    bool post(std::function<void()> job, Finished finished = {}) override;
    // Like post(), but a job still waiting in the same slot (any number but 0) is replaced: the
    // latest state wins.
    bool postLatest(int slot, std::function<void()> job, Finished finished = {}) override;
    // Takes no more jobs and lets the queued ones finish if they do so within the timeout;
    // otherwise the thread is abandoned.
    void shutdown(tw::u32 timeoutMs) override;

private:
    struct State;
    static bool ensureThread(const std::shared_ptr<State>& st);
    static void serve(const std::shared_ptr<State>& st);
    std::shared_ptr<State> st_;   // shared with the thread, which may outlive this object
};

// Work done beside the window, each piece on a thread of its own. It is counted - the jobs on the lanes
// that are had from here as well - so that the end of the program can wait for it (up to a limit); and
// it can ask whether the program is ending, to give up early. Whether anything is still running when the
// limit is reached decides how the program ends: see App::shutdown.
// The threads share the count and nothing else with this object, which may go before they do.
class Workers final : public Executor {
public:
    Workers();
    ~Workers() override;
    Workers(const Workers&) = delete;
    Workers& operator=(const Workers&) = delete;

    // False: Windows has no thread to give, and nothing was run. The caller decides what that means.
    bool run(std::function<void()> work) override;
    // For work that has to happen even then: without a thread it is done here and now, on the
    // calling thread. Only for work that is sure to end soon and waits for no Windows component.
    template <class F>
    void runOrHere(F work) {
        auto held = std::make_shared<F>(std::move(work));
        if (!run([held] { (*held)(); })) (*held)();
    }
    std::unique_ptr<WorkLane> lane(const wchar_t* threadName) override;
    bool ending() const override;
    bool onWindowThread(std::function<void()> call) override;   // (of the main window: see ui::Window::postMain)
    void failed(const char* what) noexcept override;

    void end();   // from now on ending() says so
    int running() const;
    bool waitIdle(tw::u32 timeoutMs);   // true: nothing is running any more

private:
    class CountedLane;
    struct State;
    std::shared_ptr<State> st_;
};

}   // namespace app
