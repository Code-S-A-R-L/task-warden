#include "views/perf_time_range.h"

#include <cmath>

namespace app {

using namespace tw;

namespace {
constexpr float kSeconds[kTimeRanges] = {60, 300, 900, 3600};
std::wstring labelOf(float seconds) {
    return seconds >= 3600 ? format(L"%.0f hour", seconds / 3600.f) : format(L"%.0f min", seconds / 60.f);
}
}   // namespace

std::vector<TimeRange> allTimeRanges() {
    std::vector<TimeRange> out;
    for (int i = 0; i < kTimeRanges; ++i)
        out.push_back(TimeRange{i, kSeconds[i], labelOf(kSeconds[i])});
    return out;
}

std::vector<TimeRange> timeRanges(float interval, size_t capacity) {
    constexpr float kFewestSamples = 5;   // fewer points than this are not a graph
    const float covered = interval * (float)capacity;
    std::vector<TimeRange> out;
    for (int i = 0; i < kTimeRanges; ++i) {
        const bool all = kSeconds[i] >= covered;   // everything there is: longer ranges would show the same
        const float seconds = all ? covered : kSeconds[i];
        const bool last = all || i == kTimeRanges - 1;
        if (seconds < interval * kFewestSamples && !last) continue;
        out.push_back(TimeRange{i, seconds, labelOf(seconds)});
        if (last) break;
    }
    return out;
}

int timeRangeIndex(const std::vector<TimeRange>& offered, int choice) {
    int best = 0;
    for (int i = 1; i < (int)offered.size(); ++i)
        if (std::abs(offered[(size_t)i].choice - choice) < std::abs(offered[(size_t)best].choice - choice)) best = i;
    return best;
}

size_t timeRangeSamples(const TimeRange& range, float interval, size_t capacity) {
    return std::clamp((size_t)std::lround(range.seconds / interval), (size_t)2, std::max((size_t)2, capacity));
}

std::vector<ui::Segmented::Option> timeRangeOptions(const std::vector<TimeRange>& offered) {
    std::vector<ui::Segmented::Option> options;
    for (const TimeRange& r : offered) {   // (named by the range that was picked, whatever it covers at this speed)
        const std::wstring id = format(L"range.%.0f", kSeconds[r.choice]);
        options.push_back({r.label, 0, L"", id});
    }
    return options;
}

}   // namespace app
