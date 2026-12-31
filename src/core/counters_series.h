// The values of one performance counter, each with the time it was taken: what the chart of the
// Counters page draws and what its table sums up.
#pragma once

#include <limits>

#include "core/common.h"

namespace tw {

struct CounterSample {
    double at = 0;   // monotonicSeconds()
    // not a number: the counter had none (its instance has gone, or it was not sampled for a while)
    double value = 0;
};

class CounterSeries {
public:
    static constexpr size_t kMostSamples = 7200;   // an hour at two a second, the fastest update speed there is

    void add(double at, double value);

    // The samples kept, oldest first.
    size_t size() const { return samples_.size(); }
    const CounterSample& operator[](size_t i) const { return samples_[(oldest_ + i) % samples_.size()]; }
    size_t firstSince(double at) const;   // the first sample taken at that time or later; size(): none
    double peakSince(double at) const;    // the largest value since then; 0 when there is none

    // Over everything since the counter was added. Not numbers while there has been no value.
    bool any() const { return count_ != 0; }
    double last() const { return size() ? (*this)[size() - 1].value : std::numeric_limits<double>::quiet_NaN(); }
    double average() const { return any() ? sum_ / (double)count_ : std::numeric_limits<double>::quiet_NaN(); }
    double least() const { return least_; }
    double most() const { return most_; }
    // Samples in a row that brought no value. A rate has none at first: it takes two samples.
    unsigned missed() const { return missed_; }

private:
    std::vector<CounterSample> samples_;   // grows to kMostSamples, then the oldest is overwritten
    size_t oldest_ = 0;
    u64 count_ = 0;
    double sum_ = 0;
    double least_ = std::numeric_limits<double>::quiet_NaN(), most_ = std::numeric_limits<double>::quiet_NaN();
    unsigned missed_ = 0;
};

}   // namespace tw
