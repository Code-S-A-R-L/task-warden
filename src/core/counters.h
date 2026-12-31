// Performance counters (PDH): browsing the counter namespace and sampling arbitrary counters.
// This is the engine behind the "Counters" page (Performance Monitor replacement), and it is where the
// slow lane of the system sampler gets its few counters from.
//
// The performance library asks the providers that programs and services have registered, and one that
// is broken can keep a call from ever returning. So nothing here belongs on the UI thread, and
// countersNotAnswering() tells which provider everybody is waiting for.
#pragma once

#include "core/common.h"

namespace tw {

// How a request ended.
struct CounterStatus {
    u32 code = 0;   // a status of the performance library, or a Windows error; 0 = it worked
    bool ok() const { return code == 0; }
    std::wstring text() const;   // why it did not work, in words; empty when it did
};

// ---------------------------------------------------------------- browsing
// `status`, where it is given, tells an empty answer ("there is none") from a failed one.

// All performance objects on this machine ("Processor Information", "Memory", ...), sorted. With
// `refresh` every provider is asked again (some hundred milliseconds); without, the library's own list is used.
std::vector<std::wstring> pdhEnumObjects(bool refresh = false, CounterStatus* status = nullptr);

// Counters and instances of one object. Instances is empty for single-instance objects. `refresh`
// false: accept a list of instances (processes, threads, ...) as old as the last refresh.
bool pdhEnumObjectItems(const std::wstring& object, std::vector<std::wstring>& counters,
                        std::vector<std::wstring>& instances, CounterStatus* status = nullptr, bool refresh = true);

// Builds "\Object(Instance)\Counter" (instance may be empty). Empty when object or counter is.
std::wstring pdhMakePath(const std::wstring& object, const std::wstring& instance, const std::wstring& counter,
                         CounterStatus* status = nullptr);
// Splits a path produced by pdhMakePath. Returns false if malformed. (A path that names a computer
// can be split too; only sampling it is refused.)
bool pdhParsePath(const std::wstring& path, std::wstring& object, std::wstring& instance, std::wstring& counter,
                  CounterStatus* status = nullptr);

// Explanatory help text for a counter path of this computer (may be empty).
std::wstring pdhExplain(const std::wstring& path, CounterStatus* status = nullptr);

// ---------------------------------------------------------------- who is not answering
struct CounterStall {
    std::wstring object;   // the performance object being asked, or "all performance objects"
    double seconds = 0;    // for how long already
};
// The call into the performance library, by any thread of this program, that has been going on longest,
// if that is at least `seconds`. Never waits: it is meant for a thread that is not stuck.
std::optional<CounterStall> countersNotAnswering(double seconds = 5.0);

// ---------------------------------------------------------------- sampling
// A live set of counters sampled together. Not thread-safe: use from one thread.
//
// Counter paths are taken as hostile (they come from a settings file that anyone could have
// written): a path that names another computer is refused, because sampling it would log on there.
class CounterSource;   // core/counters_source.h
class CounterSet {
public:
    CounterSet();                                                 // of the counters of this computer
    explicit CounterSet(std::shared_ptr<CounterSource> source);   // for a test: of counters it has made up
    ~CounterSet();
    CounterSet(const CounterSet&) = delete;
    CounterSet& operator=(const CounterSet&) = delete;

    // Adds a counter by full path (English or localized). Returns an id >= 0, or -1 with error set.
    // An id is never given out twice.
    int add(const std::wstring& path, std::wstring* error = nullptr);
    // Adds one counter for every instance there is: the instance is "*". Read it with values().
    int addAll(const std::wstring& path, std::wstring* error = nullptr);
    void remove(int id);
    void clear();
    size_t size() const;

    // Takes one sample of every counter. Rate counters need two collections before they are valid.
    // False when at least one performance object could not be read (the first of them in `status`); the
    // counters of the others have their values all the same.
    bool collect(CounterStatus* status = nullptr);
    // Seconds between the last two collections, as measured: what lies between two values of a counter,
    // whatever was asked for. 0 before the second one.
    double interval() const;

    // The value of a counter from the latest collection; false if there is none.
    bool value(int id, double& out) const;
    // The same with what there is to say when there is no value. A missing value is not a zero.
    struct Reading {
        bool valid = false;
        double value = 0;
        u32 missed = 0;      // collections in a row without a value (a rate counter always misses its first)
        CounterStatus why;   // the reason for the last of them
        bool dead() const { return missed >= 3; }   // not a matter of waiting for the second collection any more
    };
    Reading read(int id) const;
    // For addAll(): every instance that has a value. False when they could not be read.
    bool values(int id, const std::function<void(std::wstring_view instance, double value)>& fn);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}   // namespace tw
