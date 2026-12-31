// Copies of the program that are kept apart from every other.
#pragma once

#include <string>

namespace app::hooks {

// Copies with the same name find each other, and nobody else (see app/instance.h). Only the letters and
// digits of it count; without one it is no name, and this copy finds, and is found by, what the user runs.
// Once at most, before anything has asked for it: what has been opened under one name could not be found
// under another. A second time, or too late, ends the program (core/set_once.h).
void setInstanceName(const std::wstring& name);

}   // namespace app::hooks
