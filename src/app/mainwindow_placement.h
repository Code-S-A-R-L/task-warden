// Where the main window was when the program last ran, as the settings keep it (setting::window).
#pragma once

#include "core/common.h"

namespace app {

struct SavedPlacement {
    RECT normal{};   // when it is not maximized (WINDOWPLACEMENT::rcNormalPosition)
    bool maximized = false;
};

// "left,top,right,bottom,maximized". The file may have been damaged or edited: anything but a
// window of a sensible size, at coordinates Windows can have, is no placement.
std::optional<SavedPlacement> readPlacement(const std::wstring& text);
std::wstring placementText(const SavedPlacement& placement);

}   // namespace app
