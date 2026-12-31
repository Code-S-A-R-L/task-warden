// What Windows says about colours and the size of letters, and what it is told about our colours: the
// light or dark setting, the contrast themes, the text size, the colours of native menus.
#pragma once

#include "ui/base.h"

namespace ui {

enum class ThemeMode : int { System = 0, Dark = 1, Light = 2 };

bool systemUsesDarkTheme();
// A contrast theme is switched on in Windows (for people who need stronger contrasts).
bool systemUsesHighContrast();
// Our theme made of the colours of that contrast theme.
Theme highContrastTheme();
// "Text size" in the settings of Windows, for people who need larger letters: 1 to 2.25.
float systemTextScale();

// Windows' own controls in their current version (6), for as long as one of these lives on the calling
// thread: to be held while such a control is made (the text box somebody types into, a message box).
// The program's manifest does not ask for them, because Windows would then have to find them before
// the first instruction runs, and would not start the program at all where its side-by-side store is
// damaged. Where they cannot be had, what is made meanwhile is the plain control every Windows has.
class ModernControls {
public:
    ModernControls();
    ~ModernControls();
    ModernControls(const ModernControls&) = delete;
    ModernControls& operator=(const ModernControls&) = delete;

private:
    ULONG_PTR cookie_ = 0;
    bool active_ = false;
};

// Applies dark/light mode to native popup menus for the whole process. With `followSystem` they
// look as Windows itself wants them (a contrast theme brings its own menu colours).
void setNativeMenuTheme(bool dark, bool followSystem = false);

}   // namespace ui
