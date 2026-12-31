#include "core/fileinfo_files.h"

namespace tw {

std::wstring longPath(const std::wstring& path) {
    // The limit for a folder (MAX_PATH less the room for an 8.3 name in it), the tighter of the two.
    constexpr size_t kPlainLimit = MAX_PATH - 12;

    auto starts = [&](std::wstring_view prefix) {
        return path.compare(0, prefix.size(), prefix) == 0;
    };
    if (starts(L"\\\\?\\") || starts(L"\\\\.\\") || starts(L"\\??\\")) return path;
    const bool absolute =
        (path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) || starts(L"\\\\");
    if (absolute && path.size() < kPlainLimit) return path;

    const std::wstring full = fullPath(path);
    if (full.size() < kPlainLimit) return path;   // (empty: it names nothing, which whoever opens it will be told)
    if (full.size() >= 3 && full[1] == L':' && full[2] == L'\\') return L"\\\\?\\" + full;
    if (full.compare(0, 2, L"\\\\") == 0 && full.size() > 2 && full[2] != L'?' && full[2] != L'.')
        return L"\\\\?\\UNC\\" + full.substr(2);
    return path;
}

bool isFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(longPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool isFolder(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(longPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

Handle openForReading(const std::wstring& path) {
    return Handle(CreateFileW(longPath(path).c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
}

FindHandle::FindHandle(const std::wstring& pattern, WIN32_FIND_DATAW& found, FINDEX_SEARCH_OPS kind)
    : h_(FindFirstFileExW(longPath(pattern).c_str(), FindExInfoBasic, &found, kind, nullptr, 0)) {}

std::wstring hexText(const u8* data, size_t size, HexCase letters) {
    const wchar_t* const digits = letters == HexCase::Upper ? L"0123456789ABCDEF" : L"0123456789abcdef";
    std::wstring s(size * 2, L'0');
    for (size_t i = 0; i < size; ++i) {
        s[i * 2] = digits[data[i] >> 4];
        s[i * 2 + 1] = digits[data[i] & 15];
    }
    return s;
}

}   // namespace tw
