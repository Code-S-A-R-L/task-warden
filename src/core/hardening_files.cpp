#include "core/hardening_files.h"

#include <winternl.h>

#include <psapi.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace tw {

namespace {

const std::wstring_view kExtended = L"\\\\?\\";             // \\?\C:\...
const std::wstring_view kExtendedShare = L"\\\\?\\UNC\\";   // \\?\UNC\server\share\...

bool startsWith(std::wstring_view s, std::wstring_view prefix) {
    return s.substr(0, prefix.size()) == prefix;
}

HANDLE refuse(DWORD why) {
    SetLastError(why);
    return INVALID_HANDLE_VALUE;
}

// A path without \\?\ in front, a backslash at the end or forward slashes, to compare it with another.
std::wstring plainForm(std::wstring path) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (startsWith(path, kExtendedShare))
        path = L"\\\\" + path.substr(kExtendedShare.size());
    else if (startsWith(path, kExtended))
        path.erase(0, kExtended.size());
    while (path.size() > 3 && path.back() == L'\\')
        path.pop_back();
    return path;
}

// Where an open file or folder is: its path as Windows gives it once every link has been followed.
std::wstring whereIs(HANDLE h, DWORD form) {
    std::wstring path(512, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, path.data(), (DWORD)path.size(), form);
    if (n >= path.size()) {
        path.resize(n);
        n = GetFinalPathNameByHandleW(h, path.data(), (DWORD)path.size(), form);
    }
    path.resize(n < path.size() ? n : 0);
    return path;
}

// The file this process runs from, as the kernel names it at this moment (\Device\...): the memory
// the program was loaded into knows its file, whatever that is called by now.
std::wstring ownImageName() {
    std::wstring name(kPathCapacity, L'\0');
    name.resize(K32GetMappedFileNameW(GetCurrentProcess(), &__ImageBase, name.data(), (DWORD)name.size()));
    return name;
}

}   // namespace

HANDLE openOwnFolder(const std::wstring& dir) {
    const std::wstring asked = plainForm(dir);
    // (Without \\?\ in front Windows takes no path beyond MAX_PATH, unless the machine is set to.)
    const bool tooLong = asked.size() >= MAX_PATH && asked[1] == L':';
    Handle folder(CreateFileW((tooLong ? std::wstring(kExtended) + asked : dir).c_str(),
                              FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!folder) return INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(folder.get(), &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return refuse(ERROR_DIRECTORY);
    if (isElevated()) {
        // Opened with every link followed: it is where it was asked for only if there were none. (The
        // second form is for a path that was given with a short name, PROGRA~1, in it.)
        const bool there = equalsI(plainForm(whereIs(folder.get(), FILE_NAME_NORMALIZED)), asked) ||
                           equalsI(plainForm(whereIs(folder.get(), FILE_NAME_OPENED)), asked);
        if (!there) return refuse(ERROR_ACCESS_DENIED);
    }
    return folder.release();
}

HANDLE openOwnFileIn(HANDLE folder, const wchar_t* name, DWORD access, DWORD share, DWORD disposition) noexcept {
    const size_t length = wcslen(name);
    if (!folder || !length || length > 255 || wcspbrk(name, L"\\/:")) return refuse(ERROR_INVALID_NAME);
    UNICODE_STRING text{(USHORT)(length * sizeof(wchar_t)), (USHORT)(length * sizeof(wchar_t)),
                        const_cast<wchar_t*>(name)};
    OBJECT_ATTRIBUTES where;
    InitializeObjectAttributes(&where, &text, OBJ_CASE_INSENSITIVE, folder, nullptr);

    const bool mustExist = disposition == OPEN_EXISTING || disposition == TRUNCATE_EXISTING;
    const bool empty = disposition == CREATE_ALWAYS || disposition == TRUNCATE_EXISTING;
    const ULONG how = static_cast<ULONG>(disposition == CREATE_NEW ? FILE_CREATE
                                         : mustExist               ? FILE_OPEN
                                                                   : FILE_OPEN_IF);
    // FILE_OPEN_REPARSE_POINT: if the name is a link, the link itself is opened - and refused below -
    // instead of whatever it points at. The kernel is never asked to empty the file as it opens it:
    // that would be done before there is a chance to look at what it is.
    HANDLE raw = nullptr;
    IO_STATUS_BLOCK done{};
    const NTSTATUS status = NtCreateFile(
        &raw, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &where, &done, nullptr, FILE_ATTRIBUTE_NORMAL, share, how,
        FILE_OPEN_REPARSE_POINT | FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    if (!NT_SUCCESS(status)) {
        const DWORD why = RtlNtStatusToDosError(status);
        // (what CreateFile says when CREATE_NEW finds the name taken)
        return refuse(why == ERROR_ALREADY_EXISTS ? ERROR_FILE_EXISTS : why);
    }
    Handle file(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    const bool plain = GetFileType(file.get()) == FILE_TYPE_DISK && GetFileInformationByHandle(file.get(), &info) &&
                       !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                       info.nNumberOfLinks <= 1;
    if (!plain) {
        file.reset();
        return refuse(ERROR_ACCESS_DENIED);
    }
    if (empty && !SetEndOfFile(file.get())) {
        const DWORD why = GetLastError();
        file.reset();
        return refuse(why);
    }
    return file.release();
}

HANDLE openOwnFile(const std::wstring& path, DWORD access, DWORD share, DWORD disposition) {
    std::wstring dir = dirName(path);
    if (!dir.empty() && dir.back() == L':') dir += L'\\';   // ("C:" is wherever that drive was left, "C:\" is its root)
    const HANDLE opened = openOwnFolder(dir);
    if (opened == INVALID_HANDLE_VALUE) return opened;
    const HANDLE file = openOwnFileIn(opened, baseName(path).c_str(), access, share, disposition);
    const DWORD why = GetLastError();
    CloseHandle(opened);
    SetLastError(why);
    return file;
}

std::wstring holdOwnImage(OwnImage& image) {
    const std::wstring name = ownImageName();
    if (name.empty()) return L"Windows did not say which file this program runs from: " + errorMessage(GetLastError());
    Handle file(CreateFileW((L"\\\\?\\GLOBALROOT" + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) return L"this program's own file could not be read: " + errorMessage(GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
        return L"what goes by the name of this program's file is not an ordinary file";
    // Between asking for the name and opening it, another file may have been given that name. But now
    // that this one is held open, neither it nor a folder above it can be renamed: if the program in
    // memory still names the place where the opened file is, the two are the same file.
    const std::wstring held = whereIs(file.get(), VOLUME_NAME_NT | FILE_NAME_OPENED);
    if (held.empty() || !equalsI(held, ownImageName()))
        return L"the file in this program's place is not the one it was started from";
    std::wstring path = plainForm(whereIs(file.get(), VOLUME_NAME_DOS));
    if (path.empty()) return L"this program's file is on a disk that Windows has no drive letter for";
    image.file = std::move(file);
    image.path = std::move(path);
    return {};
}

}   // namespace tw
