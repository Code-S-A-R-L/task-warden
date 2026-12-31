// Where work goes that must not run on the window's thread, as the pages see it. The program gives them
// one that has a thread for every piece of work (Workers in app/lane.h). A test can give them one that does
// the work where it is called, on the spot, and keeps what is for the window's thread (onWindowThread)
// until the test runs it: then everything happens in one order, on one thread.
//
// Pages do not use this directly but through Background (views/view_tasks.h), which brings the result of a
// piece of work back to the window's thread.
#pragma once

#include "core/common.h"

namespace app {

// Jobs that run one after the other, away from the window's thread. So a lane is for one kind of work:
// whatever shares a lane waits for whatever is stuck in it.
class WorkLane {
public:
    // What became of a job.
    enum class Outcome {
        Done,       // it ran
        Replaced,   // a later job took its slot before it ran
        Refused,    // it was never queued: the lane is shut down, or Windows has no thread to give
        Failed,     // it threw
    };
    // Runs exactly once for every job handed in: where the job ran once it has, on the calling thread
    // (before the post returns) when it was refused or replaced.
    using Finished = std::function<void(Outcome)>;

    virtual ~WorkLane() = default;
    // False: refused (see Outcome). The job is then not run at all.
    virtual bool post(std::function<void()> job, Finished finished = {}) = 0;
    // Like post(), but a job still waiting in the same slot (any number but 0) is replaced: the latest
    // state wins.
    virtual bool postLatest(int slot, std::function<void()> job, Finished finished = {}) = 0;
    // Takes no more jobs and lets the queued ones finish if they do so within the timeout.
    virtual void shutdown(tw::u32 timeoutMs) = 0;
};

// All of it may be called from any thread. Whoever works away from the window's thread and still needs it
// there holds a share of it, so that it is there for as long as the work goes on.
class Executor {
public:
    virtual ~Executor() = default;
    // Runs a piece of work. False: there is no thread to be had, and nothing was run.
    virtual bool run(std::function<void()> work) = 0;
    virtual std::unique_ptr<WorkLane> lane(const wchar_t* threadName) = 0;   // the name has to last as long as the lane
    // The program is ending. Long work asks this from time to time, and gives up.
    virtual bool ending() const = 0;
    // Has the window's thread call this, from its message loop: later, never from inside this function.
    // False: there is no window (any more), and nobody will call it.
    virtual bool onWindowThread(std::function<void()> call) = 0;
    // A piece of work threw something other than std::bad_alloc, which is a defect: somebody is to be told.
    virtual void failed(const char* what) noexcept = 0;
};

}   // namespace app
