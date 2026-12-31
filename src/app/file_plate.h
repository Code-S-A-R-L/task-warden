// How the logo of a packaged app is shown in the lists when it is a bare white shape: on a coloured
// plate, the way the shell shows it, so that it can be seen on any background.
#pragma once

#include "core/fileinfo.h"

namespace app {

// For a logo that wants a plate (tw::PackageLogo::wantsPlate). The picture has the size of the logo.
// Any thread; asks the desktop's window manager for its colour, which is quick.
tw::IconPixels onPlate(const tw::PackageLogo& logo);

}   // namespace app
