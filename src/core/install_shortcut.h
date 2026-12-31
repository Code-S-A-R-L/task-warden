// Start menu shortcuts (.lnk files), through the Windows shell. Not available without it.
#pragma once

#include "core/common.h"

namespace tw {

bool writeShortcut(const std::wstring& file, const std::wstring& target, const std::wstring& description);
// The program a shortcut starts; empty when the file is not there, is no shortcut or cannot be read.
std::wstring shortcutTarget(const std::wstring& file);

}   // namespace tw
