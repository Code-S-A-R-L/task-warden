// Which Windows this is. Apart from core/nt.h, so that whoever only wants to know that much does not
// get the whole native interface along with it.
#pragma once

#include "core/common_types.h"

namespace tw {

// The build number of the Windows that is running (22631, 26100, ...), as the kernel has it: the
// documented functions answer by what a program's manifest says it knows. 0 when it cannot be told.
// A later Windows always has a higher number, across editions and names.
u32 osBuildNumber();

}   // namespace tw
