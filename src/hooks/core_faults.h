// A Windows that is damaged or short of memory, for tests on one that is neither.
#pragma once

#include "core/common.h"

namespace tw::hooks {

// From here on this DLL behaves as if it were damaged ("*": every optional one). haveDll() says no, and a
// call that did not ask first fails the way it would on a broken system: the library that is loaded in its
// place has none of its functions.
void blockDll(const std::wstring& name);

// The level (a Budget: 0 survival .. 3 full) the program goes by, whatever state the computer is in;
// negative: that state decides again.
void forceBudget(int level);

}   // namespace tw::hooks
