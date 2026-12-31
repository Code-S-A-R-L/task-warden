// Samples performance counters on a thread of its own, for the Counters page. The performance library
// asks providers that programs and services have registered: one that is slow holds up this thread
// and nothing else, and one that never answers is left behind with it (see stop).
#pragma once

#include <condition_variable>
#include <deque>

#include "core/counters.h"

namespace tw {

using CounterId = u64;   // the caller's own number for a counter

class CounterEngine {
public:
    struct Sample {
        double at = 0;         // monotonicSeconds() when it was taken
        u64 time = 0;          // the same as a FILETIME
        double interval = 0;   // seconds from one sample to the next, as set when it was taken
        double measured = 0;   // seconds since the sample before it, as they really were; 0: there was none
        std::vector<std::pair<CounterId, double>> values;   // not a number: the counter had no value
        // The counters that have had none for several samples in a row, and why: the instance has gone,
        // say. (A rate has no value in its first sample: that is not worth a word.)
        std::vector<std::pair<CounterId, std::wstring>> silent;
    };
    // What became of adding a counter: the parts of its path, or why it cannot be sampled.
    struct Added {
        CounterId id = 0;
        std::wstring object, instance, counter;   // empty when the path could not be taken apart
        std::wstring error;                       // empty: it is being sampled
    };
    // Both are called on the engine's thread, until it has ended - which can be after the engine
    // itself has gone. They must hold on to whatever they use.
    struct Callbacks {
        std::function<void(Sample)> onSample;
        std::function<void(Added)> onAdded;
    };

    explicit CounterEngine(Callbacks callbacks);
    ~CounterEngine() { stop(1000); }
    CounterEngine(const CounterEngine&) = delete;
    CounterEngine& operator=(const CounterEngine&) = delete;

    // Starts sampling; until then, what is added waits. False: Windows has no thread to give. Does
    // nothing when it has been started already.
    bool start();
    // Ends the thread. When it does not end within that time - it is inside a provider that does not
    // answer - it is left to itself; it ends when that call returns, if ever.
    void stop(u32 waitMs);

    void add(CounterId id, const std::wstring& path);
    void remove(CounterId id);
    // Milliseconds from one sample to the next, from now on; 0 pauses. At least kFastestMs.
    static constexpr int kFastestMs = 250;
    void setInterval(int ms);
    int interval() const;

private:
    struct State;
    static void serve(const std::shared_ptr<State>& st);
    std::shared_ptr<State> state_;   // shared with the thread
};

}   // namespace tw
