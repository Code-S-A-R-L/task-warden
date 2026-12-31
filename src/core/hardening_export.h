// Text on its way out of the program into a file another program will open.
#pragma once

#include "core/common.h"

namespace tw {

// Text for a spreadsheet cell that a spreadsheet program must not take for a formula: content
// that comes from other programs (a command line, a path) and begins with = + - @ gets an
// apostrophe in front, which such programs show as plain text.
std::wstring spreadsheetSafe(std::wstring_view text);

}   // namespace tw
