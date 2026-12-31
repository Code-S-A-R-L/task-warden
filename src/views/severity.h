// How bad a figure is: one table of limits for everything that colours one - the status bar, the
// notification area icon, the taskbar readout, the overlay, the pages.
#pragma once

#include "core/common.h"
#include "ui/base.h"

namespace app {

enum class Severity : tw::u8 { Fine, High, Critical };

struct Limits {
    float high, critical;   // from here on
};

namespace limits {
inline constexpr Limits kCpuPct{75, 90};
inline constexpr Limits kMemoryPct{82, 93};
inline constexpr Limits kGpuPct{85, 97};
inline constexpr Limits kGpuMemoryPct{85, 95};
inline constexpr Limits kGpuCelsius{78, 87};
inline constexpr Limits kDiskActivePct{80, 98};
inline constexpr Limits kVolumeUsedPct{75, 90};
inline constexpr Limits kLoadPerProcessor{1, 2};   // threads wanting a processor, for each processor there is
inline constexpr Limits kPingMs{100, 250};
inline constexpr Limits kBatteryPct{20, 10};   // (here less is worse: see severityBelow)
}   // namespace limits

constexpr Severity severityOf(float value, const Limits& l) {
    return value >= l.critical ? Severity::Critical : value >= l.high ? Severity::High : Severity::Fine;
}
constexpr Severity severityBelow(float value, const Limits& l) {
    return value <= l.critical ? Severity::Critical : value <= l.high ? Severity::High : Severity::Fine;
}

// The theme's colour for it. `fine` is the colour of a figure there is nothing to say about: the
// accent for a meter, the text colour for a number.
inline ui::Color severityColor(const ui::Theme& t, Severity s, ui::Color fine) {
    return s == Severity::Critical ? t.critical : s == Severity::High ? t.warning : fine;
}

// The colour of a meter for the used space of a volume.
inline ui::Color statusColorFor(const ui::Theme& t, float pct) {
    return severityColor(t, severityOf(pct, limits::kVolumeUsedPct), t.accent);
}

}   // namespace app
