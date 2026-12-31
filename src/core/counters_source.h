// Where a CounterSet (core/counters.h) gets its values from: the performance library of Windows, or, in
// a test, numbers that it has made up. Every status is one of the performance library, or a Windows
// error; 0: it worked.
#pragma once

#include "core/counters.h"

namespace tw {

class CounterSource {
public:
    virtual ~CounterSource() = default;
    // Seconds on a clock that is never set: the time between two collections goes by it.
    virtual double seconds() = 0;
    // False: there is no such library, or it cannot be used.
    virtual bool available() = 0;
    // The performance object a path belongs to. Empty when the path cannot be taken apart.
    virtual std::wstring objectOf(const std::wstring& path) = 0;

    // Counters are collected together that are in one query.
    using Query = void*;
    virtual u32 open(Query& query) = 0;
    virtual void close(Query query) = 0;   // and all counters in it
    virtual u32 collect(Query query) = 0;

    using Counter = void*;
    virtual u32 add(Query query, const std::wstring& path, Counter& counter) = 0;
    virtual void remove(Counter counter) = 0;
    // The value from the last collection. Anything but 0: why there is none.
    virtual u32 value(Counter counter, double& out) = 0;
    // The same for a counter that stands for all instances: `each` is told those that have a value. False:
    // they cannot be read.
    virtual bool values(Counter counter, const std::function<void(std::wstring_view instance, double value)>& each) = 0;
};

}   // namespace tw
