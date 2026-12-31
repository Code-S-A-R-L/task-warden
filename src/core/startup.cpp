#include "core/startup.h"

#include <objbase.h>
#include <oleauto.h>
#include <sddl.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>

#include "core/fileinfo.h"
#include "core/fileinfo_files.h"
#include "core/machine.h"
#include "core/machine_com.h"
#include "core/process_token.h"
#include "core/startup_parse.h"

namespace tw {

using Microsoft::WRL::ComPtr;

// The only way to the inside of a StartupItemId.
struct StartupItemIdAccess {
    static StartupItemId make(StartupSource source, bool machine, const std::wstring& owner, const std::wstring& place,
                              const std::wstring& name) {
        StartupItemId id;
        id.source_ = source;
        id.machine_ = machine;
        id.owner_ = owner;
        id.place_ = place;
        id.name_ = name;
        return id;
    }
    static StartupSource source(const StartupItemId& id) { return id.source_; }
    static bool machine(const StartupItemId& id) { return id.machine_; }
    static const std::wstring& owner(const StartupItemId& id) { return id.owner_; }
    static const std::wstring& place(const StartupItemId& id) { return id.place_; }
    static const std::wstring& name(const StartupItemId& id) { return id.name_; }
};

namespace {

using namespace startupparse;
using reg::OpenKey;
using reg::openKey;
using reg::subKeysOf;
using Source = StartupSource;

constexpr wchar_t kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunOnce[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
constexpr wchar_t kRunOnceEx[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnceEx";
constexpr wchar_t kRunWow[] = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunOnceWow[] = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce";
constexpr wchar_t kRunOnceExWow[] = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnceEx";
constexpr wchar_t kPolicyRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer\\Run";
constexpr wchar_t kAppPaths[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\";
constexpr wchar_t kUserShellFolders[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";
constexpr wchar_t kClassIds[] = L"Software\\Classes\\CLSID\\";
constexpr wchar_t kMachineEnvironment[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
// Where Windows keeps the state of packaged apps' start-up tasks: <package family>\<task>, value "State".
constexpr wchar_t kPackagedApps[] =
    L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";

// Task Manager's on/off switches. Always in the 64-bit view, also for WOW6432Node entries.
constexpr wchar_t kApprovedRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kApprovedRun32[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32";
constexpr wchar_t kApprovedFolder[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";

constexpr wchar_t kOsTaskFolder[] = L"\\Microsoft\\Windows";
constexpr int kMaxTaskFolderDepth = 16;
constexpr DWORD kLongestCommand = 1u << 20;      // bytes of a registry value that is worth reading
constexpr LONGLONG kLargestShortcut = 1 << 20;   // a .lnk file has a few kilobytes

// ================================================================ COM
class Bstr {
public:
    Bstr() = default;
    explicit Bstr(const std::wstring& s) : b_(SysAllocStringLen(s.data(), static_cast<UINT>(s.size()))) {}
    ~Bstr() { SysFreeString(b_); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    BSTR get() const noexcept { return b_; }
    BSTR* put() noexcept {
        SysFreeString(b_);
        b_ = nullptr;
        return &b_;
    }
    std::wstring str() const { return b_ ? std::wstring(b_, SysStringLen(b_)) : std::wstring(); }

private:
    BSTR b_ = nullptr;
};

// COM and the library that makes its strings, for the calling thread, whatever state it is in.
class ComScope {
public:
    bool usable() const noexcept { return present_ && com_.usable(); }
    std::wstring problem() const {   // when it is not usable
        return present_ ? hresultMessage(com_.result())
                        : std::wstring(L"Windows' COM libraries are not available, and the Task Scheduler cannot be "
                                       L"reached without them.");
    }

private:
    // false on a damaged system: everything that needs COM is then skipped
    const bool present_ = haveDll(L"ole32.dll") && haveDll(L"oleaut32.dll");
    const ComApartment com_{COINIT_MULTITHREADED};
};

// ================================================================ whose entries
std::wstring accountName(const std::wstring& sidText) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return sidText;
    const ScopeExit free{[&] {
        LocalFree(sid);
    }};
    std::wstring name, domain;
    lookupSid(sid, name, domain);   // (the SID as text when nobody knows the account)
    return domain.empty() ? name : domain + L"\\" + name;
}

// The hive with a user's settings: this process's user's, or, with a SID, the one of somebody else
// who is signed in.
RegPath userKeyOf(const std::wstring& otherSid, std::wstring_view sub) {
    return otherSid.empty() ? reg::userKey(sub) : RegPath{HKEY_USERS, otherSid + L"\\" + std::wstring(sub), 0};
}

struct DesktopUser {
    std::wstring otherSid;   // empty: the account this process runs as
    std::wstring account;    // of somebody else: the name, for reading
    bool other() const { return !otherSid.empty(); }
    RegPath key(std::wstring_view sub) const { return userKeyOf(otherSid, sub); }
};

// Whoever the desktop belongs to: the account that the shell on it runs under. With administrator
// rights from another account's password that is not the account of this process.
DesktopUser desktopUser() {
    DesktopUser user;
    if (thisMachine().ownUserOnly() || !haveDll(L"user32.dll") || !haveDll(L"advapi32.dll")) return user;
    DWORD pid = 0;
    const HWND shell = GetShellWindow();
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid) return user;
    if (isElevated()) enablePrivilege(SE_DEBUG_NAME);   // another account's process cannot be asked without it
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    const std::wstring sid = userSidOf(process.get()), own = ownUserSid();
    if (sid.empty() || own.empty() || sid == own) return user;
    // not ours to read: then our own is what can be shown
    if (!openKey(userKeyOf(sid, L"Software"), KEY_QUERY_VALUE)) return user;
    user.otherSid = sid;
    user.account = accountName(sid);
    return user;
}

bool userVariable(const DesktopUser& user, const std::wstring& name, std::wstring& value) {
    for (const wchar_t* key : {L"Volatile Environment", L"Environment"}) {
        const RegPath k = user.key(key);
        if (regReadStringRaw(k.root, k.path.c_str(), name.c_str(), value, k.view)) return true;
    }
    return false;
}

// Fills in the %variables% that belong to another user (%APPDATA%, %USERPROFILE%, ...), which this
// process has too, with other values.
std::wstring fillInOf(const DesktopUser& user, const std::wstring& s) {
    std::wstring out;
    size_t at = 0;
    while (at < s.size()) {
        const size_t open = s.find(L'%', at);
        const size_t close = open == std::wstring::npos ? open : s.find(L'%', open + 1);
        if (close == std::wstring::npos) break;
        std::wstring value;
        if (close > open + 1 && userVariable(user, s.substr(open + 1, close - open - 1), value)) {
            out += s.substr(at, open - at) + value;
            at = close + 1;
        } else {
            out += s.substr(at, close - at);
            at = close;   // this sign may be the beginning of the next one
        }
    }
    return out + s.substr(at);
}

std::wstring expandFor(const DesktopUser& user, const std::wstring& s) {
    if (!user.other() || s.find(L'%') == std::wstring::npos) return expandEnv(s);
    return expandEnv(fillInOf(user, fillInOf(user, s)));   // twice: a user's variable may be made of others
}

// ================================================================ finding programs
// Which drives are looked at. A letter that stands for a network folder can block for seconds
// when the server is gone.
class LocalDrives {
public:
    bool has(wchar_t letter) {
        const size_t i = size_t((letter | 0x20) - L'a');
        if (i >= known_.size()) return false;
        if (!known_[i]) {
            const wchar_t root[] = {letter, L':', L'\\', 0};
            const UINT type = GetDriveTypeW(root);
            known_[i] = type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK ? 'y' : 'n';
        }
        return known_[i] == 'y';
    }

private:
    std::array<char, 26> known_{};
};

// The folders in which the user's shell looks for a program without a path: the system's first,
// then the PATH of the machine and of the user as they are set now. (Not this process's PATH: that
// is as old as the process, and whoever started it chose it.) Folders on the network are left out.
std::vector<std::wstring> searchDirsOf(const DesktopUser& user, LocalDrives& drives) {
    std::vector<std::wstring> dirs{windowsDir() + L"\\System32", windowsDir()};
    for (const RegPath& key : {reg::machineKey(kMachineEnvironment), user.key(L"Environment")}) {
        std::wstring path;
        if (!regReadStringRaw(key.root, key.path.c_str(), L"Path", path, key.view)) continue;
        for (const std::wstring& part : split(expandFor(user, path), L';')) {
            std::wstring dir = unquote(part);
            while (dir.size() > 3 && dir.back() == L'\\')
                dir.pop_back();
            if (isDrivePath(dir) && drives.has(dir[0])) dirs.push_back(std::move(dir));
        }
    }
    return dirs;
}

// ================================================================ is a file Windows' own?
// In the Windows folder, signed by Microsoft Windows, and not a program that runs what it is told
// to. A signature takes a while to check, so the answer is kept as long as the file does not change.
bool isWindowsOwn(const std::wstring& path) {
    if (!isDrivePath(path) || !startsWithI(path, windowsDir() + L"\\") || runsOtherCode(baseName(path))) return false;
    WIN32_FILE_ATTRIBUTE_DATA file{};
    if (!GetFileAttributesExW(longPath(path).c_str(), GetFileExInfoStandard, &file) ||
        (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    struct Verdict {
        u64 size = 0, written = 0;
        bool own = false;
    };
    struct Cache {
        std::mutex mu;
        std::unordered_map<std::wstring, Verdict> verdicts;
    };
    static Cache& cache = *new Cache;   // never destroyed: a background thread may still be listing entries at the end
    Verdict v{(u64)file.nFileSizeHigh << 32 | file.nFileSizeLow, fileTimeToU64(file.ftLastWriteTime)};
    const std::wstring key = toLower(path);
    {
        std::lock_guard lk(cache.mu);
        const auto it = cache.verdicts.find(key);
        if (it != cache.verdicts.end() && it->second.size == v.size && it->second.written == v.written)
            return it->second.own;
    }
    const SignatureInfo signature = verifySignature(path);
    v.own = signature.state == SignState::Valid && startsWithI(signature.signer, L"Microsoft Windows");
    std::lock_guard lk(cache.mu);
    cache.verdicts[key] = v;
    return v.own;
}

// ================================================================ one listing
struct RunKey {
    bool machine;   // HKLM, else HKCU
    const wchar_t* path;
    const wchar_t* approved;   // StartupApproved subkey; null where Windows offers no switch
    Source source;
    bool wow64;
};

constexpr RunKey kRunKeys[] = {
    {false, kRun, kApprovedRun, Source::RegistryRun, false},
    {false, kRunWow, kApprovedRun32, Source::RegistryRun, true},
    {true, kRun, kApprovedRun, Source::RegistryRun, false},
    {true, kRunWow, kApprovedRun32, Source::RegistryRun, true},
    {false, kPolicyRun, nullptr, Source::RegistryRun, false},
    {true, kPolicyRun, nullptr, Source::RegistryRun, false},
    {false, kRunOnce, nullptr, Source::RegistryRunOnce, false},
    {false, kRunOnceWow, nullptr, Source::RegistryRunOnce, true},
    {true, kRunOnce, nullptr, Source::RegistryRunOnce, false},
    {true, kRunOnceWow, nullptr, Source::RegistryRunOnce, true},
};

// RunOnceEx has its entries one level further down, in sections.
constexpr RunKey kSectionedRunKeys[] = {
    {false, kRunOnceEx, nullptr, Source::RegistryRunOnce, false},
    {true, kRunOnceEx, nullptr, Source::RegistryRunOnce, false},
    {true, kRunOnceExWow, nullptr, Source::RegistryRunOnce, true},
};

bool approvedEnabled(HKEY approvedKey, const std::wstring& valueName) {
    if (!approvedKey) return true;
    BYTE data[64];
    DWORD size = sizeof(data), type = 0;
    if (RegQueryValueExW(approvedKey, valueName.c_str(), nullptr, &type, data, &size) != ERROR_SUCCESS) return true;
    return approvedSaysEnabled(type, data, size);
}

std::wstring quoteIfNeeded(const std::wstring& path) {
    const bool quoted = path.size() >= 2 && path.front() == L'"';
    return !quoted && path.find(L' ') != std::wstring::npos ? L"\"" + path + L"\"" : path;
}

VARIANT indexVariant(LONG i) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = i;
    return v;
}

HRESULT connectTaskService(ComPtr<ITaskService>& service) {
    HRESULT hr = CoCreateInstance(__uuidof(TaskScheduler), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service));
    if (FAILED(hr)) return hr;
    VARIANT none;
    VariantInit(&none);
    return service->Connect(none, none, none, none);
}

// Is this folder of the Task Scheduler the one that is looked through, or one inside it?
bool taskFolderInReach(const std::wstring& folderPath) {
    const std::wstring all = thisMachine().taskFolder();
    return all == L"\\" || equalsI(folderPath, all) || startsWithI(folderPath, all + L"\\");
}

enum class Tasks { AtStartup, AtStartupWithWindowsOwn, All };

class Listing {
public:
    Listing() : user_(desktopUser()) {
        lookup_.expand = [this](const std::wstring& s) {
            return expandFor(user_, s);
        };
        lookup_.exists = [this](const std::wstring& path) {
            return isDrivePath(path) && drives_.has(path[0]) && isFile(path);
        };
        lookup_.appPath = [this](const std::wstring& exe) {
            return appPath(exe);
        };
        lookup_.searchDirs = searchDirsOf(user_, drives_);
    }
    Listing(const Listing&) = delete;   // (the lookup points back into the object)
    Listing& operator=(const Listing&) = delete;

    void registry() {
        for (const RunKey& key : kRunKeys)
            runKey(key, key.path);
        for (const RunKey& key : kSectionedRunKeys) {
            const OpenKey sections = openKey(place(key.machine, key.path), KEY_ENUMERATE_SUB_KEYS);
            if (!sections) continue;
            for (const std::wstring& section : subKeysOf(sections.get()))
                runKey(key, std::wstring(key.path) + L"\\" + section);
        }
        packagedApps();
    }
    void folders() {
        startupFolder(false);
        startupFolder(true);
    }
    void tasks(Tasks which);
    std::vector<StartupItem> take() { return std::move(items_); }

private:
    RegPath place(bool machine, std::wstring_view sub) const { return machine ? reg::machineKey(sub) : user_.key(sub); }

    // An item with what all kinds have in common.
    StartupItem item(Source source, bool machine, const std::wstring& place, const std::wstring& name) const {
        StartupItem it;
        it.source = source;
        it.allUsers = machine;
        it.needsElevation = (machine || user_.other()) && !isElevated();
        if (!machine) it.account = user_.account;
        it.keyPath = place;
        it.name = it.valueName = name;
        it.id = StartupItemIdAccess::make(source, machine, machine ? std::wstring() : user_.otherSid, place, name);
        return it;
    }

    std::wstring appPath(const std::wstring& exe) {
        for (const bool machine : {false, true}) {   // (one key for both views since Windows 7)
            const RegPath key = place(machine, kAppPaths + exe);
            std::wstring value;
            if (!regReadStringRaw(key.root, key.path.c_str(), nullptr, value, key.view)) continue;
            value = unquote(lookup_.expand(value));
            if (lookup_.exists(value)) return value;
        }
        return {};
    }

    void runKey(const RunKey& spec, const std::wstring& path);
    void packagedApps();
    std::wstring startupFolderPath(bool machine) const;
    void startupFolder(bool machine);
    bool followShortcut(const std::wstring& file, Shortcut& shortcut) const;

    struct Trigger {
        bool starts = false;      // a system start or a sign-in sets it off
        bool everybody = false;   // ... whoever it is that signs in
        std::wstring user;        // ... or only this one, as the task names him
    };
    struct Action {
        std::wstring command, imagePath;
        bool windowsOwn = false;   // all of it (there may be several)
    };
    static Trigger triggerOf(ITaskDefinition* definition);
    Action actionOf(ITaskDefinition* definition, bool weigh);
    bool isWindowsHandler(const std::wstring& classId);
    bool isDesktopUser(const std::wstring& name);
    void taskFolder(ITaskFolder* folder, const std::wstring& path, int depth, Tasks which);
    void task(IRegisteredTask* task, const std::wstring& folder, Tasks which);

    const DesktopUser user_;
    LocalDrives drives_;
    ProgramLookup lookup_;
    Handle token_;                               // of this process, to ask what it may change
    std::wstring desktopSid_, desktopAccount_;   // filled in by isDesktopUser when a task asks for it
    std::vector<StartupItem> items_;
};

// ================================================================ registry entries
void Listing::runKey(const RunKey& spec, const std::wstring& path) {
    const OpenKey key = openKey(place(spec.machine, path), KEY_QUERY_VALUE);
    if (!key) return;
    // closed without a switch: every entry reads as enabled
    const OpenKey approved = openKey(spec.approved ? place(spec.machine, spec.approved) : RegPath{}, KEY_QUERY_VALUE);

    std::vector<wchar_t> name(16384);   // registry value names are limited to 16383 characters
    std::vector<BYTE> data(4096);
    for (DWORD index = 0;;) {
        DWORD nameLen = static_cast<DWORD>(name.size()), dataLen = static_cast<DWORD>(data.size()), type = 0;
        const LSTATUS r = RegEnumValueW(key.get(), index, name.data(), &nameLen, nullptr, &type, data.data(), &dataLen);
        if (r == ERROR_MORE_DATA && dataLen > data.size() && dataLen <= kLongestCommand) {
            data.resize(dataLen);
            continue;   // same index again with a buffer that fits
        }
        if (r != ERROR_SUCCESS && r != ERROR_MORE_DATA) break;   // ERROR_NO_MORE_ITEMS
        ++index;
        // the default value is not an entry
        if (r != ERROR_SUCCESS || nameLen == 0 || (type != REG_SZ && type != REG_EXPAND_SZ)) continue;

        std::wstring command(reinterpret_cast<const wchar_t*>(data.data()), dataLen / sizeof(wchar_t));
        command.resize(wcsnlen(command.c_str(), command.size()));
        if (trim(command).empty()) continue;

        StartupItem it = item(spec.source, spec.machine, path, std::wstring(name.data(), nameLen));
        it.location = std::wstring(spec.machine ? L"HKLM\\" : L"HKCU\\") + path +
                      (it.account.empty() ? std::wstring() : L"  (" + it.account + L")");
        it.imagePath = resolveProgram(command.substr(0, command.find(L'|')),
                                      lookup_);   // (RunOnceEx: "file.dll|function|arguments")
        it.command = std::move(command);
        it.wow64 = spec.wow64;
        it.canToggle = spec.approved != nullptr;
        it.enabled = approvedEnabled(approved.get(), it.valueName);
        items_.push_back(std::move(it));
    }
}

// Packaged apps declare their start-up tasks in the package; the user's hive has whether each is on.
void Listing::packagedApps() {
    enum State : DWORD { Disabled, DisabledByUser, Enabled, DisabledByPolicy, EnabledByPolicy };
    const OpenKey families = openKey(user_.key(kPackagedApps), KEY_ENUMERATE_SUB_KEYS);
    if (!families) return;
    for (const std::wstring& family : subKeysOf(families.get())) {
        const OpenKey apps = openKey(families.get(), family.c_str(), KEY_ENUMERATE_SUB_KEYS);
        if (!apps) continue;
        for (const std::wstring& task : subKeysOf(apps.get())) {
            DWORD state = 0;
            if (!regReadDword(apps.get(), task.c_str(), L"State", state) || state > EnabledByPolicy) continue;
            StartupItem it = item(Source::PackagedApp, false, std::wstring(kPackagedApps) + L"\\" + family, task);
            it.name =
                family.substr(0, family.find(L'_')) + L" (" + task + L")";   // "Vendor.App_<hash of the publisher>"
            it.location =
                L"Packaged app: " + family + (it.account.empty() ? std::wstring() : L"  (" + it.account + L")");
            it.command = L"Start-up task " + task + L" of the packaged app " + family;
            it.enabled = state == Enabled || state == EnabledByPolicy;
            it.canToggle = false;   // Windows keeps more than this one value about it
            items_.push_back(std::move(it));
        }
    }
}

// ================================================================ Startup folders
std::wstring Listing::startupFolderPath(bool machine) const {
    if (std::optional<std::wstring> named = thisMachine().startupFolder(machine)) return std::move(*named);
    if (!machine && user_.other()) {
        // The shell would answer for the account of this process.
        const RegPath key = user_.key(kUserShellFolders);
        std::wstring path;
        if (!regReadStringRaw(key.root, key.path.c_str(), L"Startup", path, key.view)) return {};
        path = expandFor(user_, path);
        return isDrivePath(path) ? path : std::wstring();
    }
    if (!haveDll(L"shell32.dll") || !haveDll(L"ole32.dll")) return {};   // no shell: its folders are not listed
    PWSTR raw = nullptr;
    const HRESULT hr =
        SHGetKnownFolderPath(machine ? FOLDERID_CommonStartup : FOLDERID_Startup, KF_FLAG_DONT_VERIFY, nullptr, &raw);
    const ScopeExit free{[&] {
        CoTaskMemFree(raw);
    }};
    return SUCCEEDED(hr) && raw ? std::wstring(raw) : std::wstring();
}

// Reads a shortcut without resolving it: that may search the disk or pop up UI. Our own reader
// takes nearly every shortcut there is. The rest - to things that are described by the shell's own
// identifiers only - are left to the shell, but not with administrator rights: anybody can put a
// file into his own Startup folder, and must not have the shell's parsers work on it as administrator.
bool Listing::followShortcut(const std::wstring& path, Shortcut& shortcut) const {
    {
        const Handle file = openForReading(path);
        LARGE_INTEGER size{};
        if (!file || GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileSizeEx(file.get(), &size) ||
            size.QuadPart <= 0 || size.QuadPart > kLargestShortcut)
            return false;
        std::vector<u8> data(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &got, nullptr) ||
            !parseShortcut(data.data(), got, shortcut))
            return false;
    }
    shortcut.target = lookup_.expand(shortcut.target);
    if (!shortcut.target.empty()) return true;
    if (isElevated()) return false;

    const ComScope com;
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    if (!com.usable() ||
        FAILED(CoCreateInstance(__uuidof(ShellLink), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
        return false;
    if (FAILED(link.As(&persist)) || FAILED(persist->Load(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE)))
        return false;
    std::vector<wchar_t> buf(32768);   // the longest path there is
    if (FAILED(link->GetPath(buf.data(), static_cast<int>(buf.size()), nullptr, 0))) return false;
    shortcut.target = buf.data();
    return !shortcut.target.empty();
}

void Listing::startupFolder(bool machine) {
    const std::wstring dir = startupFolderPath(machine);
    if (dir.empty()) return;
    const OpenKey approved = openKey(place(machine, kApprovedFolder), KEY_QUERY_VALUE);

    WIN32_FIND_DATAW fd;
    const FindHandle find(dir + L"\\*", fd);
    if (!find) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring fileName = fd.cFileName;
        if (equalsI(fileName, L"desktop.ini")) continue;
        const std::wstring fullPath = dir + L"\\" + fileName;

        StartupItem it = item(Source::StartupFolder, machine, dir, fileName);
        it.location = machine ? std::wstring(L"Startup folder (all users)")
                              : L"Startup folder (" + (it.account.empty() ? L"current user" : it.account) + L")";
        it.command = quoteIfNeeded(fullPath);
        it.imagePath = fullPath;
        if (endsWithI(fileName, L".lnk")) {
            it.name.resize(fileName.size() - 4);
            Shortcut shortcut;
            if (followShortcut(fullPath, shortcut)) {
                it.imagePath = shortcut.target;
                it.command = quoteIfNeeded(shortcut.target);
                if (!shortcut.arguments.empty()) it.command += L" " + shortcut.arguments;
            }
            // Otherwise (shortcut to a shell item, unreadable file) the .lnk itself stands in.
        }
        it.enabled = approvedEnabled(approved.get(), it.valueName);
        items_.push_back(std::move(it));
    } while (FindNextFileW(find.get(), &fd));
}

// ================================================================ scheduled tasks
Listing::Trigger Listing::triggerOf(ITaskDefinition* definition) {
    Trigger found;
    ComPtr<ITriggerCollection> triggers;
    LONG count = 0;
    if (FAILED(definition->get_Triggers(&triggers)) || !triggers || FAILED(triggers->get_Count(&count))) return found;
    for (LONG i = 1; i <= count; ++i) {
        ComPtr<ITrigger> trigger;
        TASK_TRIGGER_TYPE2 type = TASK_TRIGGER_EVENT;
        VARIANT_BOOL enabled = VARIANT_TRUE;
        if (FAILED(triggers->get_Item(i, &trigger)) || !trigger || FAILED(trigger->get_Type(&type))) continue;
        if (type != TASK_TRIGGER_LOGON && type != TASK_TRIGGER_BOOT) continue;
        trigger->get_Enabled(&enabled);
        if (enabled == VARIANT_FALSE) continue;   // a switched-off trigger never fires
        found.starts = true;
        Bstr user;
        ComPtr<ILogonTrigger> logon;
        if (type == TASK_TRIGGER_LOGON && SUCCEEDED(trigger.As(&logon))) logon->get_UserId(user.put());
        if (std::wstring name = trim(user.str()); name.empty())
            found.everybody = true;
        else
            found.user = std::move(name);
    }
    return found;
}

// The program behind a COM class that a task runs, by the machine's registration. A user can
// register the same class for himself and so take its place: then it is not Windows' own.
bool Listing::isWindowsHandler(const std::wstring& classId) {
    if (!isClassId(classId) || reg::keyExists(user_.key(kClassIds + classId))) return false;
    const RegPath server = reg::machineKey(kClassIds + classId + L"\\InprocServer32");
    std::wstring path;
    if (!regReadStringRaw(server.root, server.path.c_str(), nullptr, path, server.view)) return false;
    path = unquote(expandEnv(path));
    if (path.find_first_of(L"\\/") == std::wstring::npos) path = windowsDir() + L"\\System32\\" + path;
    return isWindowsOwn(path);
}

// What a task does: the command of its first "start a program" action; one that only runs COM
// handlers gets a descriptive stand-in. `weigh`: also find out whether all of it is Windows' own.
Listing::Action Listing::actionOf(ITaskDefinition* definition, bool weigh) {
    Action found;
    std::wstring handler;
    ComPtr<IActionCollection> actions;
    LONG count = 0;
    if (FAILED(definition->get_Actions(&actions)) || !actions || FAILED(actions->get_Count(&count))) return found;
    found.windowsOwn = weigh && count > 0;
    for (LONG i = 1; i <= count; ++i) {
        ComPtr<IAction> action;
        TASK_ACTION_TYPE type = TASK_ACTION_SEND_EMAIL;
        bool own = false;
        if (SUCCEEDED(actions->get_Item(i, &action)) && action && SUCCEEDED(action->get_Type(&type))) {
            ComPtr<IExecAction> exec;
            ComPtr<IComHandlerAction> com;
            if (type == TASK_ACTION_EXEC && SUCCEEDED(action.As(&exec))) {
                Bstr path, arguments;
                exec->get_Path(path.put());
                exec->get_Arguments(arguments.put());
                const std::wstring program = trim(path.str());
                // The path field normally holds just the program, so try it whole before guessing
                // where arguments might start.
                std::wstring image =
                    program.empty() ? std::wstring() : findProgram(unquote(lookup_.expand(program)), lookup_);
                if (image.empty() && !program.empty()) image = resolveProgram(program, lookup_);
                own = found.windowsOwn && isWindowsOwn(image);
                if (found.command.empty() && !program.empty()) {
                    found.imagePath = std::move(image);
                    found.command = quoteIfNeeded(program);
                    if (const std::wstring args = arguments.str(); !args.empty()) found.command += L" " + args;
                }
            } else if (type == TASK_ACTION_COM_HANDLER && SUCCEEDED(action.As(&com))) {
                Bstr classId;
                if (SUCCEEDED(com->get_ClassId(classId.put()))) {
                    if (handler.empty()) handler = L"COM handler " + classId.str();
                    own = found.windowsOwn && isWindowsHandler(classId.str());
                }
            }
        }
        found.windowsOwn = found.windowsOwn && own;
    }
    if (found.command.empty()) found.command = std::move(handler);
    return found;
}

// Whether a task's trigger means the person whose entries are being listed. Tasks name an account
// as a SID, as DOMAIN\name or as the bare name.
bool Listing::isDesktopUser(const std::wstring& name) {
    if (desktopSid_.empty()) {
        desktopSid_ = user_.other() ? user_.otherSid : ownUserSid();
        desktopAccount_ = user_.other() ? user_.account : accountName(desktopSid_);
    }
    if (equalsI(name, desktopSid_) || equalsI(name, desktopAccount_)) return true;
    return name.find(L'\\') == std::wstring::npos && equalsI(name, baseName(desktopAccount_));
}

// Whether the token may rewrite the task, which is what put_Enabled needs. Tasks are secured like
// files; most are writable by administrators only.
bool canModifyTask(IRegisteredTask* task, HANDLE token) {
    if (!token) return false;
    Bstr sddl;
    const LONG info = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    if (FAILED(task->GetSecurityDescriptor(info, sddl.put())) || !sddl.get()) return false;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.get(), SDDL_REVISION_1, &sd, nullptr)) return false;
    const ScopeExit free{[&] {
        LocalFree(sd);
    }};
    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    PRIVILEGE_SET privileges{};
    DWORD privilegesSize = sizeof(privileges), granted = 0;
    BOOL allowed = FALSE;
    return AccessCheck(sd, token, FILE_GENERIC_WRITE, &mapping, &privileges, &privilegesSize, &granted, &allowed) &&
           allowed;
}

void Listing::task(IRegisteredTask* task, const std::wstring& folder, Tasks which) {
    ComPtr<ITaskDefinition> definition;
    if (FAILED(task->get_Definition(&definition)) || !definition) return;
    const Trigger trigger = triggerOf(definition.Get());
    if (which != Tasks::All && !trigger.starts) return;
    Bstr name;
    if (FAILED(task->get_Name(name.put()))) return;

    const bool inOsFolder = equalsI(folder, kOsTaskFolder) || startsWithI(folder, std::wstring(kOsTaskFolder) + L"\\");
    Action action = actionOf(definition.Get(), inOsFolder && which != Tasks::All);
    if (action.windowsOwn && which == Tasks::AtStartup) return;

    ComPtr<ITaskSettings> settings;
    VARIANT_BOOL enabled = VARIANT_TRUE, hidden = VARIANT_FALSE;
    task->get_Enabled(&enabled);
    if (SUCCEEDED(definition->get_Settings(&settings)) && settings) settings->get_Hidden(&hidden);

    StartupItem it = item(Source::ScheduledTask, false, folder, name.str());
    it.location = L"Task Scheduler: " + folder + (hidden != VARIANT_FALSE ? L"  (hidden task)" : L"");
    it.command = std::move(action.command);
    it.imagePath = std::move(action.imagePath);
    it.enabled = enabled != VARIANT_FALSE;
    it.partOfWindows = action.windowsOwn;
    it.allUsers = trigger.everybody;
    it.account =
        trigger.everybody || trigger.user.empty() || isDesktopUser(trigger.user) ? std::wstring() : trigger.user;
    it.needsElevation = !canModifyTask(task, token_.get());
    items_.push_back(std::move(it));
}

void Listing::taskFolder(ITaskFolder* folder, const std::wstring& path, int depth, Tasks which) {
    ComPtr<IRegisteredTaskCollection> tasks;
    LONG count = 0;
    if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks && SUCCEEDED(tasks->get_Count(&count))) {
        for (LONG i = 1; i <= count; ++i) {
            ComPtr<IRegisteredTask> one;
            if (SUCCEEDED(tasks->get_Item(indexVariant(i), &one)) && one) task(one.Get(), path, which);
        }
    }
    if (depth >= kMaxTaskFolderDepth) return;
    ComPtr<ITaskFolderCollection> folders;
    count = 0;
    if (FAILED(folder->GetFolders(0, &folders)) || !folders || FAILED(folders->get_Count(&count))) return;
    for (LONG i = 1; i <= count; ++i) {
        ComPtr<ITaskFolder> sub;
        Bstr subPath;
        if (FAILED(folders->get_Item(indexVariant(i), &sub)) || !sub || FAILED(sub->get_Path(subPath.put()))) continue;
        taskFolder(sub.Get(), subPath.str(), depth + 1, which);
    }
}

void Listing::tasks(Tasks which) {
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    const std::wstring rootPath = thisMachine().taskFolder();
    if (FAILED(connectTaskService(service)) || FAILED(service->GetFolder(Bstr(rootPath).get(), &root)) || !root) return;
    Handle process;   // AccessCheck wants an impersonation token; identifying is all it is good for
    HANDLE copy = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, process.put()) &&
        DuplicateToken(process.get(), SecurityIdentification, &copy))
        token_.reset(copy);
    taskFolder(root.Get(), rootPath, 0, which);
}

// ================================================================ switching
std::wstring gone(const std::wstring& name) {
    return L"\"" + name + L"\" is no longer there; nothing was changed.";
}

std::wstring writeApproved(const RegPath& key, const std::wstring& valueName, bool enabled) {
    const ApprovedValue value = approvedValue(enabled, nowFileTime());
    const LONG rc = reg::writeBinary(key, valueName.c_str(), value.data(), static_cast<DWORD>(value.size()));
    return rc == ERROR_SUCCESS ? std::wstring() : errorMessage(static_cast<DWORD>(rc));
}

std::wstring setTaskEnabled(const std::wstring& folderPath, const std::wstring& name, bool enabled) {
    if (!taskFolderInReach(folderPath))
        return L"This task is not in the folder of the Task Scheduler that is looked through here.";
    const ComScope com;
    if (!com.usable()) return com.problem();
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> folder;
    ComPtr<IRegisteredTask> task;
    HRESULT hr = connectTaskService(service);
    if (SUCCEEDED(hr)) hr = service->GetFolder(Bstr(folderPath.empty() ? L"\\" : folderPath).get(), &folder);
    if (SUCCEEDED(hr)) hr = folder->GetTask(Bstr(name).get(), &task);
    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
        return gone(name);
    if (SUCCEEDED(hr)) hr = task->put_Enabled(enabled ? VARIANT_TRUE : VARIANT_FALSE);
    return SUCCEEDED(hr) ? std::wstring() : hresultMessage(hr);
}

std::wstring setRunEnabled(const StartupItemId& id, bool enabled) {
    using Id = StartupItemIdAccess;
    const std::wstring &path = Id::place(id), &name = Id::name(id);
    const auto spec = std::find_if(std::begin(kRunKeys), std::end(kRunKeys),
                                   [&](const RunKey& k) { return k.machine == Id::machine(id) && path == k.path; });
    if (spec == std::end(kRunKeys) || !spec->approved)
        return L"A policy sets this entry; only the policy can take it away.";
    const auto place = [&](std::wstring_view sub) {
        return Id::machine(id) ? reg::machineKey(sub) : userKeyOf(Id::owner(id), sub);
    };
    const OpenKey run = openKey(place(path), KEY_QUERY_VALUE);
    if (!run || RegQueryValueExW(run.get(), name.c_str(), nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        return gone(name);
    return writeApproved(place(spec->approved), name, enabled);
}

std::wstring setFolderEnabled(const StartupItemId& id, bool enabled) {
    using Id = StartupItemIdAccess;
    if (!isFile(Id::place(id) + L"\\" + Id::name(id))) return gone(Id::name(id));
    return writeApproved(Id::machine(id) ? reg::machineKey(kApprovedFolder) : userKeyOf(Id::owner(id), kApprovedFolder),
                         Id::name(id), enabled);
}

std::vector<StartupItem> listEntries(Tasks which) {
    const ComScope com;   // the Task Scheduler is COM
    Listing listing;
    if (which != Tasks::All) {
        listing.registry();
        listing.folders();
    }
    if (com.usable()) listing.tasks(which);
    return listing.take();
}

}   // namespace

// ================================================================ public API
std::vector<StartupItem> enumStartupItems() {
    return listEntries(Tasks::AtStartup);
}
std::vector<StartupItem> enumStartupItemsAndWindowsTasks() {
    return listEntries(Tasks::AtStartupWithWindowsOwn);
}
std::vector<StartupItem> enumAllScheduledTasks() {
    return listEntries(Tasks::All);
}

std::wstring setStartupEnabled(const StartupItemId& id, bool enabled) {
    if (id.empty()) return errorMessage(ERROR_INVALID_PARAMETER);
    if (std::wstring no = thisMachine().refusal(); !no.empty()) return no;
    switch (StartupItemIdAccess::source(id)) {
        case Source::RegistryRun: return setRunEnabled(id, enabled);
        case Source::StartupFolder: return setFolderEnabled(id, enabled);
        case Source::ScheduledTask:
            return setTaskEnabled(StartupItemIdAccess::place(id), StartupItemIdAccess::name(id), enabled);
        case Source::PackagedApp: return L"Windows has the switch for packaged apps in Settings > Apps > Startup.";
        case Source::RegistryRunOnce: break;
    }
    return L"RunOnce entries run a single time and cannot be switched off.";
}

}   // namespace tw
