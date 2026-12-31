// Where the graphs go on the Performance page when there is one for each logical processor: in columns and
// rows that fill the pane, and scrolled by whole rows when there are too many for it.
#pragma once

#include <vector>

#include "ui/base.h"

namespace app {

struct CellGrid {
    // No cell gets smaller than this, its title included, as long as the pane itself is not. What does not
    // fit is scrolled to.
    static constexpr float kLeastWidth = 72, kLeastHeight = 40;
    static constexpr float kGap = 10;   // between two of them

    std::vector<ui::Rect> cells;   // one for every graph; empty: it is not on the screen
    int rows = 0;                  // all there are
    int rowsShown = 0;             // those that fit
    int topRow = 0;                // the first of these
    bool scrolled = false;         // not all of them fit, and the scroll bar is needed
    ui::Rect scrollBar;            // at the right edge of the area; empty when it is not needed
};
// `topRow`: the row that is to be the first on the screen; the nearest that can be is taken.
CellGrid arrangeCells(const ui::Rect& area, int count, int topRow);

}   // namespace app
