// What the modules that read other people's files (core/fileinfo.h) have in common: paths of any
// length, handles that close themselves, and one answer to running out of memory.
#pragma once

#include "core/common.h"

#include <exception>

namespace tw {

// For reading a file that others may have open for anything at all.
inline constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// Bytes. Windows starts no larger program, so nothing beyond this is read through from end to end.
inline constexpr u64 kLargestProgram = 4ull << 30;

// The form of `path` that Windows' file functions take whatever its length. They stop at MAX_PATH
// unless the program's manifest and a machine-wide policy both say otherwise; the \\?\ form works
// regardless, but switches off the clean-up Windows does on a path ("/", ".", "..", a relative path),
// so that is done here first. A path that is short enough, and one that already is in a \\?\ or
// \\.\ form, comes back unchanged. Not for functions of the shell or of user32: few of those take a
// long path in any form.
std::wstring longPath(const std::wstring& path);

// Is there something of this kind at the path? (What a link leads to is not looked at.)
bool isFile(const std::wstring& path);
bool isFolder(const std::wstring& path);

// Opens a file to read it from start to end, whoever else has it open. Null when it cannot be read.
Handle openForReading(const std::wstring& path);

// FindFirstFileExW / FindNextFileW over everything `pattern` matches.
class FindHandle {
public:
    FindHandle(const std::wstring& pattern, WIN32_FIND_DATAW& found, FINDEX_SEARCH_OPS kind = FindExSearchNameMatch);
    FindHandle(const FindHandle&) = delete;
    FindHandle& operator=(const FindHandle&) = delete;
    ~FindHandle() {
        if (h_ != INVALID_HANDLE_VALUE) FindClose(h_);
    }
    HANDLE get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE h_;
};

enum class HexCase : u8 { Lower, Upper };
std::wstring hexText(const u8* data, size_t size, HexCase letters);

// fn(), or `otherwise` when there is no memory for it: the caller learns that nothing could be found
// out about the file, as it does for a file that cannot be opened.
template <class T, class Fn>
T answerOr(T otherwise, Fn&& fn) noexcept {
    try {
        return fn();
    } catch (const std::exception&) {
        return otherwise;
    }
}

}   // namespace tw
