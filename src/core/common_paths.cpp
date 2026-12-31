#include "core/common.h"

#include "core/process_token.h"
#include "core/seams.h"

namespace tw {

namespace {

constexpr DWORD kLongestPath = 32768;   // what the kernel can name at all

// For the functions that fill a buffer with text and return its length, or, when the buffer is too
// small, the size it takes. `fill(buffer, size)`; empty on failure.
template <class Fill>
std::wstring textOf(Fill fill) {
    std::wstring buf(MAX_PATH, L'\0');
    while (buf.size() <= kLongestPath) {
        const DWORD n = fill(buf.data(), (DWORD)buf.size());
        if (!n) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.resize(std::max<size_t>(n, buf.size()) + 1);
    }
    return {};
}

std::wstring environmentVariable(const wchar_t* name) {
    return textOf([&](wchar_t* buf, DWORD size) { return GetEnvironmentVariableW(name, buf, size); });
}

bool isDriveRoot(std::wstring_view p) {
    return p.size() >= 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' &&
           p[2] == L'\\';
}
bool isAbsolute(std::wstring_view p) {
    return isDriveRoot(p) || (p.size() > 2 && p.starts_with(L"\\\\"));
}

bool isFolder(const std::wstring& path, DWORD& attributes) {
    attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

}   // namespace

// ================================================================ Windows and this program
const std::wstring& windowsDir() {
    // The system's own folder, not GetWindowsDirectory's: on a terminal server that one can be a
    // folder in the user's profile. (Never destroyed: threads may ask to the very end.)
    static const std::wstring& dir = *new std::wstring([] {
        std::wstring s = textOf([](wchar_t* buf, DWORD size) { return (DWORD)GetSystemWindowsDirectoryW(buf, size); });
        return s.empty() ? std::wstring(L"C:\\Windows") : s;
    }());
    return dir;
}

std::wstring exePath() {
    // Unlike the others this function cuts the path short to fit, and then returns the size of the buffer.
    std::wstring buf(1024, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        if (!n) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        if (buf.size() > kLongestPath) return {};
        buf.resize(buf.size() * 2);
    }
}

std::wstring processImagePath(HANDLE process) {
    // Windows says only that a buffer is too small, not what it takes. The first size does for nearly every program.
    for (const DWORD size : {DWORD(1024), kLongestPath}) {
        std::wstring buf(size, L'\0');
        DWORD n = size;
        if (QueryFullProcessImageNameW(process, 0, buf.data(), &n)) {
            buf.resize(n);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
    }
    return {};
}

std::wstring fullPath(const std::wstring& path) {
    return textOf([&](wchar_t* buf, DWORD size) { return GetFullPathNameW(path.c_str(), size, buf, nullptr); });
}

std::wstring expandEnv(std::wstring_view s) {
    const std::wstring in(s);
    const DWORD need = ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
    if (!need) return in;
    std::wstring out(need, L'\0');
    const DWORD got = ExpandEnvironmentStringsW(in.c_str(), out.data(), need);
    if (!got || got > need) return in;   // (a variable changed in between)
    out.resize(got - 1);
    return out;
}

// ================================================================ the kernel's path names
namespace {

// The devices behind the drive letters, and behind volumes mounted in a folder.
class VolumeMap {
public:
    using Entries = std::vector<std::pair<std::wstring, std::wstring>>;   // \Device\HarddiskVolume3 -> C:

    // The map as it is, read on first use.
    std::shared_ptr<const Entries> current() {
        {
            std::lock_guard lk(mu_);
            if (entries_) return entries_;
        }
        return read(false);
    }
    // A fresh map, for a volume the current one does not know (it may have been mounted since).
    // Null when the last one is too recent: volumes without a letter or a folder - recovery
    // partitions, the shadow copies of a running backup - stay unknown however often one looks.
    std::shared_ptr<const Entries> renewed() {
        {
            std::lock_guard lk(mu_);
            const u64 now = GetTickCount64();
            if (now - readAt_ < kRereadMs) return nullptr;
            readAt_ = now;
        }
        return read(true);
    }

private:
    static constexpr u64 kRereadMs = 5000;

    // Asks Windows outside the lock: a thread with a known path never waits for this.
    std::shared_ptr<const Entries> read(bool mountedFolders) {
        auto fresh = std::make_shared<Entries>();
        wchar_t drives[512];
        const DWORD n = GetLogicalDriveStringsW(_countof(drives) - 1, drives);
        if (n && n < _countof(drives)) {
            for (const wchar_t* d = drives; *d; d += wcslen(d) + 1) {
                const wchar_t letter[3] = {d[0], L':', 0};
                wchar_t device[512];
                if (QueryDosDeviceW(letter, device, _countof(device))) fresh->emplace_back(device, letter);
            }
        }
        if (mountedFolders) addMountedFolders(*fresh);
        std::lock_guard lk(mu_);
        entries_ = fresh;
        readAt_ = GetTickCount64();
        return fresh;
    }

    // Volumes that have no letter but appear as a folder of another one.
    static void addMountedFolders(Entries& entries) {
        wchar_t volume[MAX_PATH];
        const HANDLE find = FindFirstVolumeW(volume, _countof(volume));
        if (find == INVALID_HANDLE_VALUE) return;
        const ScopeExit close{[&] {
            FindVolumeClose(find);
        }};
        do {
            // "\\?\Volume{...}\": the name of its device is asked for without the prefix and the last backslash.
            const std::wstring_view name(volume);
            if (name.size() < 6 || name.back() != L'\\') continue;
            const std::wstring bare(name.substr(4, name.size() - 5));
            wchar_t device[512], folders[1024];
            DWORD got = 0;
            if (!QueryDosDeviceW(bare.c_str(), device, _countof(device))) continue;
            if (!GetVolumePathNamesForVolumeNameW(volume, folders, _countof(folders), &got)) continue;
            std::wstring folder = folders;      // the first of its names
            if (folder.size() <= 3) continue;   // none, or a drive letter, which the map has
            if (folder.back() == L'\\') folder.pop_back();
            entries.emplace_back(device, folder);
        } while (FindNextVolumeW(find, volume, _countof(volume)));
    }

    std::mutex mu_;
    std::shared_ptr<const Entries> entries_;
    u64 readAt_ = 0;
};

VolumeMap& volumeMap() {
    static VolumeMap& m = *new VolumeMap;   // never destroyed: threads may ask to the very end
    return m;
}

// `prefix` at the start of `s`, ending there or at a backslash.
bool startsWithName(std::wstring_view s, std::wstring_view prefix) {
    return startsWithI(s, prefix) && (s.size() == prefix.size() || s[prefix.size()] == L'\\');
}

bool translate(const VolumeMap::Entries& entries, std::wstring_view nt, std::wstring& out) {
    for (const auto& [device, place] : entries) {
        if (!startsWithName(nt, device)) continue;
        out = place + std::wstring(nt.substr(device.size()));
        return true;
    }
    return false;
}

// What follows a network redirector's name: "server\share\x", or, for a mapped drive,
// ";Z:0000000000012345\server\share\x".
std::wstring networkPath(std::wstring_view rest) {
    while (!rest.empty() && rest[0] == L';') {
        const size_t slash = rest.find(L'\\');
        if (slash == std::wstring_view::npos) break;
        rest.remove_prefix(slash + 1);
    }
    return L"\\\\" + std::wstring(rest);
}

}   // namespace

std::wstring ntPathToDos(std::wstring_view nt) {
    if (nt.starts_with(L"\\??\\") || nt.starts_with(L"\\\\?\\")) {
        const std::wstring_view rest = nt.substr(4);
        if (startsWithI(rest, L"UNC\\")) return L"\\\\" + std::wstring(rest.substr(4));
        if (rest.size() >= 2 && rest[1] == L':') return std::wstring(rest);
        return L"\\\\?\\" + std::wstring(rest);   // a volume by its identifier, a pipe: their only Win32 form
    }
    constexpr std::wstring_view kSystemRoot = L"\\SystemRoot", kMup = L"\\Device\\Mup\\",
                                kLanman = L"\\Device\\LanmanRedirector\\";
    if (startsWithName(nt, kSystemRoot)) return windowsDir() + std::wstring(nt.substr(kSystemRoot.size()));
    if (startsWithI(nt, kMup)) return networkPath(nt.substr(kMup.size()));
    if (startsWithI(nt, kLanman)) return networkPath(nt.substr(kLanman.size()));
    if (!startsWithI(nt, L"\\Device\\")) return std::wstring(nt);

    std::wstring dos;
    if (translate(*volumeMap().current(), nt, dos)) return dos;
    if (startsWithI(nt, L"\\Device\\HarddiskVolume")) {
        const auto renewed = volumeMap().renewed();
        if (renewed && translate(*renewed, nt, dos)) return dos;
    }
    return std::wstring(nt);
}

// ================================================================ folders
bool createFolders(const std::wstring& path) {
    // Where the folders begin: behind "C:\" or "\\server\share\", with or without \\?\ in front.
    size_t at = 0;
    bool onShare = false;
    if (startsWithI(path, L"\\\\?\\UNC\\")) {
        at = 8;
        onShare = true;
    } else if (path.starts_with(L"\\\\?\\")) {
        at = 4;
    } else if (path.starts_with(L"\\\\")) {
        at = 2;
        onShare = true;
    }
    if (onShare) {
        const size_t server = path.find(L'\\', at);
        if (server == std::wstring::npos) return false;
        const size_t share = path.find(L'\\', server + 1);
        at = share == std::wstring::npos ? path.size() : share + 1;
    } else {
        if (!isDriveRoot(std::wstring_view(path).substr(at))) return false;   // relative to what, nobody can say
        at += 3;
    }
    for (size_t i = at; i <= path.size(); ++i)
        if (i == path.size() || path[i] == L'\\')
            CreateDirectoryW(path.substr(0, i).c_str(), nullptr);   // (most exist already)
    DWORD attributes = 0;
    return isFolder(path, attributes);
}

// ================================================================ the program's own folder
constinit SetOnce<std::wstring> seam::appDataRoot;

namespace {

// Where Windows itself says the profile of the user this process runs as is: from the machine's
// list of profiles, which takes administrator rights to change. Empty when it cannot be told.
std::wstring profileDirFromMachine() {
    const std::wstring sid = haveDll(L"advapi32.dll") ? ownUserSid() : std::wstring();
    if (sid.empty()) return {};
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\" + sid;
    std::wstring path;
    if (!regReadStringRaw(HKEY_LOCAL_MACHINE, key.c_str(), L"ProfileImagePath", path, KEY_WOW64_64KEY)) return {};
    // The profiles of the system's own accounts are stored relative to the Windows folder. That
    // one is known without the environment; a path with any other variable in it is not used.
    constexpr std::wstring_view kRoot = L"%systemroot%", kDrive = L"%systemdrive%";
    if (startsWithI(path, kRoot))
        path = windowsDir() + path.substr(kRoot.size());
    else if (startsWithI(path, kDrive))
        path = windowsDir().substr(0, 2) + path.substr(kDrive.size());
    if (path.size() < 4 || !isDriveRoot(path) || path.find(L'%') != std::wstring::npos) return {};
    return path;
}

// The folder that the program's own folder is in.
std::wstring roamingDir() {
    if (const std::wstring& root = seam::appDataRoot.get(); !root.empty()) return root;
    // With administrator rights the environment is not to be believed: it comes from whoever
    // started this copy, and would let them choose where an administrator's process keeps (and
    // writes) its files. When the machine does not say where the profile is, there is no folder.
    if (isElevated()) {
        const std::wstring profile = profileDirFromMachine();
        return profile.empty() ? std::wstring() : profile + L"\\AppData\\Roaming";
    }
    // Otherwise the environment already knows; asking the shell would load shell32 and friends on
    // the startup path just for one string.
    if (std::wstring roaming = environmentVariable(L"APPDATA"); isAbsolute(roaming)) return roaming;
    const std::wstring profile = environmentVariable(L"USERPROFILE");
    return isAbsolute(profile) ? profile + L"\\AppData\\Roaming" : std::wstring();
}

// The first run under this name: brings the settings along from the folder the program kept under
// its former name. They are copied, not moved; the old folder is left as it was. Not done with
// administrator rights: any program of the user can put another file there, or a link to one that
// only an administrator may read. A link is not followed in any case.
void carryOverFormerSettings(const std::wstring& roaming, const std::wstring& dir) {
    if (isElevated()) return;
    const std::wstring former = roaming + L"\\" + product::kFormerName + L"\\settings.ini";
    const DWORD attributes = GetFileAttributesW(former.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return;
    CopyFileW(former.c_str(), (dir + L"\\settings.ini").c_str(), TRUE);
}

std::wstring prepareAppDataDir() {
    const std::wstring roaming = roamingDir();
    if (roaming.empty()) return {};
    const std::wstring dir = roaming + L"\\" + product::kName;
    if (CreateDirectoryW(dir.c_str(), nullptr))
        carryOverFormerSettings(roaming, dir);
    else if (GetLastError() == ERROR_PATH_NOT_FOUND)
        createFolders(dir);
    DWORD attributes = 0;
    if (!isFolder(dir, attributes)) return {};
    // A folder that is really a link leads wherever a program without rights has pointed it.
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) && isElevated()) return {};
    return dir;
}

}   // namespace

std::wstring appDataDir() {
    struct Known {
        std::mutex mu;
        std::wstring dir;
    };
    static Known& known = *new Known;   // never destroyed: threads may ask to the very end
    std::lock_guard lk(known.mu);
    if (known.dir.empty()) known.dir = prepareAppDataDir();   // a failure is not remembered: it may pass
    return known.dir;
}

}   // namespace tw
