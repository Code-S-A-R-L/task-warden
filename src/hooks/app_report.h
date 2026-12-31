// The report of a run (the switch "timing"): how start-up went, and what drawing has cost so far.
#pragma once

#include "hooks/app_drawing.h"
#include "ui/widget_window.h"

namespace app::hooks {

// `clipFaults`: in all that was drawn for the window. False: the file could not be written.
bool writeTimingReport(const std::wstring& path, const ui::Window& win, const TestDrawing& drawing, ui::u32 clipFaults);

}   // namespace app::hooks
