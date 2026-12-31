#include "app/settings_text.h"

#include "core/common.h"

namespace app {

using namespace tw;

namespace {

// A settings file is a few kilobytes. These bounds are for one that is damaged, or was made to do harm.
constexpr size_t kMaxKeyLength = 128, kMaxValueLength = 256 * 1024, kMaxSettings = 4096;

// Values are trimmed when they are read, so that "theme = 1" typed by hand works. One that begins or
// ends with a space (or looks quoted) is therefore written in quotes.
bool needsQuotes(const std::wstring& v) {
    return !v.empty() &&
           (iswspace(v.front()) || iswspace(v.back()) || (v.size() >= 2 && v.front() == L'"' && v.back() == L'"'));
}

void parse(std::wstring_view text, SettingValues& out) {
    while (!text.empty() && out.size() < kMaxSettings) {
        const size_t end = text.find(L'\n');
        const std::wstring_view line = trimmedView(text.substr(0, end));
        text.remove_prefix(end == std::wstring_view::npos ? text.size() : end + 1);
        if (line.empty() || line[0] == L'#') continue;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring_view::npos) continue;
        const std::wstring_view key = trimmedView(line.substr(0, eq));
        std::wstring_view value = trimmedView(line.substr(eq + 1));
        if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
            value = value.substr(1, value.size() - 2);
        if (key.empty() || key.size() > kMaxKeyLength || value.size() > kMaxValueLength) continue;
        std::wstring clean(value);
        for (wchar_t& ch : clean)
            if (ch < L' ' && ch != L'\t') ch = L' ';
        out[std::wstring(key)] = std::move(clean);
    }
}

}   // namespace

std::wstring_view trimmedView(std::wstring_view s) {
    while (!s.empty() && iswspace(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && iswspace(s.back()))
        s.remove_suffix(1);
    return s;
}

bool parseSettings(std::string_view bytes, SettingValues& out) {
    // What an editor may have put in front: a byte-order mark. It also says how the text is
    // stored; this program itself writes UTF-8 without one.
    const auto starts = [&](std::string_view mark) {
        return bytes.substr(0, mark.size()) == mark;
    };
    if (starts("\xFE\xFF")) return false;
    if (starts("\xFF\xFE")) {
        std::wstring wide((bytes.size() - 2) / sizeof(wchar_t), L'\0');
        memcpy(wide.data(), bytes.data() + 2, wide.size() * sizeof(wchar_t));
        parse(wide, out);
    } else {
        parse(widen(starts("\xEF\xBB\xBF") ? bytes.substr(3) : bytes), out);
    }
    return true;
}

std::string settingsText(const SettingValues& values) {
    std::wstring text = L"# Task Warden settings\r\n";
    for (auto& [k, v] : values)
        text += k + (needsQuotes(v) ? L"=\"" + v + L"\"" : L"=" + v) + L"\r\n";
    return narrow(text);
}

}   // namespace app
