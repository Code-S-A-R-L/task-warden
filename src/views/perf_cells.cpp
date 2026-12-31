#include "views/perf_cells.h"

#include "ui/controls.h"

namespace app {

using namespace ui;

CellGrid arrangeCells(const Rect& area, int count, int topRow) {
    constexpr float kGap = CellGrid::kGap;
    constexpr float kBar = ScrollBar::kThickness;
    CellGrid grid;
    if (count <= 0) return grid;
    const auto rowsFor = [count](int cols) {
        return (count + cols - 1) / cols;
    };
    const auto mostThatFit = [](float room, float least) {
        return std::max(1, (int)((room + kGap) / (least + kGap)));
    };
    Rect inner = area;
    const int mostRows = mostThatFit(inner.h, CellGrid::kLeastHeight);
    int mostCols = mostThatFit(inner.w, CellGrid::kLeastWidth);
    // A few wide columns while everything fits in them; more, narrower ones when it does not.
    int cols = std::min(mostCols, count <= 4 ? 2 : count <= 16 ? 4 : count <= 36 ? 6 : 8);
    while (cols < mostCols && rowsFor(cols) > mostRows)
        ++cols;
    grid.scrolled = rowsFor(cols) > mostRows;
    if (grid.scrolled) {   // too many processors for the pane even so: whole rows are scrolled to
        inner.w = std::max(CellGrid::kLeastWidth, inner.w - kBar);
        mostCols = mostThatFit(inner.w, CellGrid::kLeastWidth);
        cols = std::min(cols, mostCols);
        grid.scrollBar = Rect{area.r() - kBar, area.y, kBar, area.h};
    }
    grid.rows = rowsFor(cols);
    grid.rowsShown = std::min(grid.rows, mostRows);
    grid.topRow = std::clamp(topRow, 0, grid.rows - grid.rowsShown);
    const float w = (inner.w - kGap * (float)(cols - 1)) / (float)cols;
    const float h = (inner.h - kGap * (float)(grid.rowsShown - 1)) / (float)grid.rowsShown;
    grid.cells.resize((size_t)count);
    for (int i = 0; i < count; ++i) {
        const int row = i / cols - grid.topRow;
        if (row < 0 || row >= grid.rowsShown) continue;
        grid.cells[(size_t)i] = Rect{inner.x + (float)(i % cols) * (w + kGap), inner.y + (float)row * (h + kGap), w, h};
    }
    return grid;
}

}   // namespace app
