#include "core/counters_series.h"

#include <cmath>

namespace tw {

void CounterSeries::add(double at, double value) {
    // (an infinite one is of no more use)
    if (!std::isfinite(value)) value = std::numeric_limits<double>::quiet_NaN();
    if (samples_.size() < kMostSamples) {
        samples_.push_back(CounterSample{at, value});
    } else {
        samples_[oldest_] = CounterSample{at, value};
        oldest_ = (oldest_ + 1) % samples_.size();
    }
    if (std::isnan(value)) {
        ++missed_;
        return;
    }
    missed_ = 0;
    least_ = any() ? std::min(least_, value) : value;
    most_ = any() ? std::max(most_, value) : value;
    sum_ += value;
    ++count_;
}

size_t CounterSeries::firstSince(double at) const {
    size_t low = 0, high = size();
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if ((*this)[middle].at < at)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

double CounterSeries::peakSince(double at) const {
    double peak = 0;
    for (size_t i = firstSince(at); i < size(); ++i)
        if (const double v = (*this)[i].value; v > peak) peak = v;   // (false for "no value")
    return peak;
}

}   // namespace tw
