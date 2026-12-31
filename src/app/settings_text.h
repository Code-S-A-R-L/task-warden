// The text of the settings file: one "key=value" per line, "#" in front of a remark. Any program of the
// user can write to that file, so whatever is in it, reading it gives settings within bounds. Touches no file.
#pragma once

#include <map>
#include <string>
#include <string_view>

namespace app {

using SettingValues = std::map<std::wstring, std::wstring>;

// The settings in the contents of a file, as an editor may have stored it: UTF-8, or UTF-16 with its mark.
// Lines that are none are passed over. False: the text is stored in a way that is not understood.
bool parseSettings(std::string_view bytes, SettingValues& out);
// The contents of the file for these settings, in UTF-8: what parseSettings reads back as the same.
std::string settingsText(const SettingValues& values);

// Without the spaces and the like at both ends.
std::wstring_view trimmedView(std::wstring_view s);

}   // namespace app
