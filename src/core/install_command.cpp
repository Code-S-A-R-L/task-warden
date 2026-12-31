#include "core/install_command.h"

namespace tw {

namespace {

// Can this be the path of one file? Not when it goes on into an argument: "cmd /c C:\x\app.exe" has a
// word that begins with a slash, and a second drive. (A slash inside a word may stand for a backslash.)
bool canBePath(std::wstring_view s) {
    if (s.find_first_of(L"\"<>|*?") != std::wstring_view::npos || s.find(L':', 2) != std::wstring_view::npos)
        return false;
    for (size_t at = s.find(L'/'); at != std::wstring_view::npos; at = s.find(L'/', at + 1))
        if (at && iswspace(s[at - 1])) return false;
    return true;
}

}   // namespace

CommandParts splitCommand(std::wstring_view command) {
    const std::wstring s = trim(command);
    if (s.empty()) return {};
    // The program from `from` to `to`, the arguments from `rest` on.
    const auto cut = [&s](size_t from, size_t to, size_t rest) {
        return CommandParts{s.substr(from, to - from),
                            rest < s.size() ? trim(std::wstring_view(s).substr(rest)) : std::wstring()};
    };
    if (s[0] == L'"') {
        const size_t close = std::min(s.find(L'"', 1), s.size());
        return cut(1, close, close + 1);
    }
    const std::wstring lower = toLower(s), extension = L".exe";
    for (size_t at = lower.find(extension); at != std::wstring::npos; at = lower.find(extension, at + 1)) {
        const size_t end = at + extension.size();
        if (end < s.size() && !iswspace(s[end]) && s[end] != L'"') continue;
        if (!canBePath(std::wstring_view(s).substr(0, end))) break;
        return cut(0, end, end);
    }
    const auto space = std::find_if(s.begin(), s.end(), [](wchar_t ch) { return iswspace(ch) != 0; });
    const size_t end = (size_t)(space - s.begin());
    return cut(0, end, end);
}

}   // namespace tw
