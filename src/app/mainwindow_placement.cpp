#include "app/mainwindow_placement.h"

namespace app {

using namespace tw;

std::optional<SavedPlacement> readPlacement(const std::wstring& text) {
    constexpr i64 kFarthest = 32767, kLeastWidth = 400, kLeastHeight = 300;
    i64 v[5]{};
    if (swscanf_s(text.c_str(), L"%lld,%lld,%lld,%lld,%lld", &v[0], &v[1], &v[2], &v[3], &v[4]) != 5) return {};
    for (int i = 0; i < 4; ++i)
        if (v[i] < -kFarthest || v[i] > kFarthest) return {};
    if (v[2] - v[0] < kLeastWidth || v[3] - v[1] < kLeastHeight) return {};
    return SavedPlacement{RECT{(LONG)v[0], (LONG)v[1], (LONG)v[2], (LONG)v[3]}, v[4] != 0};
}

std::wstring placementText(const SavedPlacement& placement) {
    const RECT& r = placement.normal;
    return format(L"%ld,%ld,%ld,%ld,%d", r.left, r.top, r.right, r.bottom, placement.maximized ? 1 : 0);
}

}   // namespace app
