// What the machine's firmware reports about the last start.
#pragma once

#include "core/common_types.h"

namespace tw {

// How long the firmware took before it handed over to Windows, in milliseconds (Task Manager calls
// it "Last BIOS time"); 0 when the firmware does not say.
u32 lastBiosTimeMs();

}   // namespace tw
