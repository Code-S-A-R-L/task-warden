#include "core/install_files.h"

#include "core/fileinfo_files.h"

namespace tw {

namespace {

const wchar_t kStagedEnding[] = L".new";
const wchar_t kAsideEnding[] = L".old-";   // and the time, in hexadecimal: every one has a name of its own

std::wstring asideName(const std::wstring& file) {
    return file + kAsideEnding + format(L"%llx", nowFileTime());
}

// Is this the name of a staged or stepped-aside copy of the program file `program`?
bool isLeftoverOf(const std::wstring& name, const wchar_t* program) {
    if (equalsI(name, std::wstring(program) + kStagedEnding)) return true;
    const std::wstring stem = std::wstring(program) + kAsideEnding;
    return name.size() > stem.size() && startsWithI(name, stem) &&
           std::all_of(name.begin() + (ptrdiff_t)stem.size(), name.end(),
                       [](wchar_t ch) { return iswxdigit(ch) != 0; });
}

bool isLeftover(const std::wstring& name, std::initializer_list<const wchar_t*> programs) {
    return std::any_of(programs.begin(), programs.end(),
                       [&](const wchar_t* program) { return isLeftoverOf(name, program); });
}

// The names of everything in a folder.
std::vector<std::wstring> namesIn(const std::wstring& dir) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found{};
    const FindHandle find(dir + L"\\*", found);
    if (!find) return names;
    do {
        if (wcscmp(found.cFileName, L".") != 0 && wcscmp(found.cFileName, L"..") != 0)
            names.emplace_back(found.cFileName);
    } while (FindNextFileW(find.get(), &found));
    return names;
}

bool isMissing(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

// Renames one staged file into place. What was there before is kept under `aside`; when the new one
// does not get there, it goes back, and `aside` is empty again.
std::wstring place(ProgramFile& f) {
    const std::wstring name = baseName(f.target);
    if (programExists(f.target)) {
        f.aside = asideName(f.target);
        if (!MoveFileExW(f.target.c_str(), f.aside.c_str(), 0)) {
            const DWORD why = GetLastError();
            f.aside.clear();
            return L"could not replace " + name + L": " + errorMessage(why);
        }
    }
    if (MoveFileExW(f.staged.c_str(), f.target.c_str(), 0)) {
        f.placed = true;
        return {};
    }
    const DWORD why = GetLastError();
    // (never leave nothing there)
    if (!f.aside.empty() && MoveFileExW(f.aside.c_str(), f.target.c_str(), 0)) f.aside.clear();
    return L"could not replace " + name + L": " + errorMessage(why);
}

// Undoes place(), as far as that is possible.
void takeBack(ProgramFile& f) {
    if (!MoveFileExW(f.target.c_str(), f.staged.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
    f.placed = false;
    if (!f.aside.empty() && MoveFileExW(f.aside.c_str(), f.target.c_str(), 0)) f.aside.clear();
}

}   // namespace

bool programExists(const std::wstring& path) {
    return isFile(path);
}

bool isSameFile(HANDLE file, const std::wstring& path) {
    const Handle other(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                                   nullptr));
    FILE_ID_INFO a{}, b{};
    if (!other || !GetFileInformationByHandleEx(file, FileIdInfo, &a, sizeof(a)) ||
        !GetFileInformationByHandleEx(other.get(), FileIdInfo, &b, sizeof(b)))
        return false;
    return a.VolumeSerialNumber == b.VolumeSerialNumber && memcmp(&a.FileId, &b.FileId, sizeof(a.FileId)) == 0;
}

std::wstring stageFile(HANDLE source, ProgramFile& file) {
    const std::wstring name = baseName(file.target), staged = file.target + kStagedEnding;
    const auto failed = [&](const wchar_t* what) {
        const DWORD why = GetLastError();
        return L"could not " + std::wstring(what) + L" " + name + L": " + errorMessage(why);
    };
    const Handle out(
        CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!out) return failed(L"write a copy of");
    file.staged = staged;
    const LARGE_INTEGER start{};
    if (!SetFilePointerEx(source, start, nullptr, FILE_BEGIN)) return failed(L"read");
    std::vector<u8> buf(256 * 1024);
    for (;;) {
        DWORD got = 0, put = 0;
        if (!ReadFile(source, buf.data(), (DWORD)buf.size(), &got, nullptr)) return failed(L"read");
        if (!got) break;
        if (!WriteFile(out.get(), buf.data(), got, &put, nullptr) || put != got) return failed(L"write a copy of");
    }
    return FlushFileBuffers(out.get()) ? std::wstring() : failed(L"write a copy of");
}

std::wstring placeFiles(std::vector<ProgramFile>& files) {
    for (size_t i = 0; i < files.size(); ++i) {
        const std::wstring err = place(files[i]);
        if (err.empty()) continue;
        for (size_t k = i; k-- > 0;)
            takeBack(files[k]);
        std::wstring stuck;
        for (const ProgramFile& f : files) {
            if (f.placed)
                stuck += L"; " + baseName(f.target) + L" was replaced already and could not be put back";
            else if (!f.aside.empty())
                stuck += L"; the previous " + baseName(f.target) + L" could not be put back and is kept as " + f.aside;
        }
        return err + (stuck.empty() ? std::wstring(L"; nothing was changed") : stuck);
    }
    for (ProgramFile& f : files) {
        if (f.aside.empty() || DeleteFileW(f.aside.c_str())) continue;
        f.oldInUse = true;
        // (if not even that: the next install sweeps it)
        MoveFileExW(f.aside.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    return {};
}

void dropStaged(const std::vector<ProgramFile>& files) {
    for (const ProgramFile& f : files)
        if (!f.placed && !f.staged.empty()) DeleteFileW(f.staged.c_str());
}

Removal removeProgramFile(const std::wstring& file) {
    if (DeleteFileW(file.c_str()) || isMissing(GetLastError())) return Removal::Gone;
    const std::wstring aside = asideName(file);
    const std::wstring& left = MoveFileExW(file.c_str(), aside.c_str(), 0) ? aside : file;
    return MoveFileExW(left.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) ? Removal::AtRestart : Removal::Failed;
}

Removal removeProgramFolder(const std::wstring& dir, std::initializer_list<const wchar_t*> names) {
    if (RemoveDirectoryW(dir.c_str()) || isMissing(GetLastError())) return Removal::Gone;
    if (GetLastError() == ERROR_DIR_NOT_EMPTY) {
        // (A folder that is not empty when Windows next starts would not be deleted then either.)
        for (const std::wstring& name : namesIn(dir))
            if (!isLeftover(name, names)) return Removal::NotOurs;
    }
    return MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) ? Removal::AtRestart : Removal::Failed;
}

void sweepAside(const std::wstring& dir, std::initializer_list<const wchar_t*> names) {
    for (const std::wstring& name : namesIn(dir))
        if (isLeftover(name, names)) DeleteFileW((dir + L"\\" + name).c_str());
}

}   // namespace tw
