// The time ranges the Performance and Counters pages offer ("1 min" ... "1 hour"), and how many
// values of the history each of them is. The history of the Performance page holds a fixed number of
// values: at a fast update speed it does not reach back an hour, and the longest range is then named
// by what it really covers.
#pragma once

#include "ui/controls.h"

namespace app {

struct TimeRange {
    int choice = 0;      // 0..kTimeRanges-1: what the user picked, whatever it is called at this speed
    float seconds = 0;   // what it covers
    std::wstring label;
};
constexpr int kTimeRanges = 4;

// All of them, for a page whose history has the time of every value.
std::vector<TimeRange> allTimeRanges();
// What can be offered with this much history (`capacity` values, `interval` seconds apart).
std::vector<TimeRange> timeRanges(float interval, size_t capacity);
// The offered range nearest to `choice`: its position in `offered`.
int timeRangeIndex(const std::vector<TimeRange>& offered, int choice);
// The number of values in it.
size_t timeRangeSamples(const TimeRange& range, float interval, size_t capacity);
std::vector<ui::Segmented::Option> timeRangeOptions(const std::vector<TimeRange>& offered);

}   // namespace app
