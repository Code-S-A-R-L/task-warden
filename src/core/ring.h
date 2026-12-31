// A rolling history of samples: what graphs are drawn from.
//
// Not synchronised: one thread fills and reads it (in the window program the UI thread, which puts the
// samples in when the sampler has delivered them).
#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <vector>

namespace tw {

// Fixed-capacity ring of samples; index 0 is the oldest retained sample.
class Ring {
public:
    explicit Ring(size_t capacity = 3600) : data_(std::max<size_t>(1, capacity)) {}
    // A sample that is not a number (a rate over no time, a broken counter) is kept as 0: whoever
    // draws or adds up a history can rely on every value in it being finite.
    void push(float v) {
        data_[(head_ + count_) % data_.size()] = std::isfinite(v) ? v : 0.f;
        if (count_ < data_.size())
            ++count_;
        else
            head_ = (head_ + 1) % data_.size();
    }
    size_t size() const { return count_; }
    float at(size_t i) const {
        assert(i < count_);
        return data_[(head_ + i) % data_.size()];
    }
    float back() const { return count_ ? at(count_ - 1) : 0.f; }
    float maxOver(size_t lastN) const {
        float m = 0;
        size_t n = std::min(lastN, count_);
        for (size_t i = count_ - n; i < count_; ++i)
            m = std::max(m, at(i));
        return m;
    }
    void clear() { head_ = count_ = 0; }

private:
    std::vector<float> data_;
    size_t head_ = 0, count_ = 0;
};

}   // namespace tw
