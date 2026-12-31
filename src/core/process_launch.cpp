#include "core/process_launch.h"

// first: it renames ShellExecute to ShellExecuteW, in the interfaces of the shell's COM headers too
#include <shellapi.h>
#include <shlobj.h>   // second: it brings the OLE headers that exdisp.h takes for granted

#include <appmodel.h>
#include <exdisp.h>
#include <oleauto.h>
#include <shldisp.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include "core/machine_com.h"
#include "core/machine_elevation.h"
#include "core/process_token.h"
#include "core/process_windows.h"

namespace tw {

using Microsoft::WRL::ComPtr;

DWORD startProgramAs(HANDLE token, const ProgramStart& how) {
    if (!token) return startProgram(how);
    return startProgramWith(how, nullptr, [&](DWORD flags, STARTUPINFOW& si, PROCESS_INFORMATION& pi) {
        return CreateProcessWithTokenW(token, 0, how.program, how.commandLine, flags, how.environment, how.folder, &si,
                                       &pi);
    });
}

// ================================================================ what a typed command line names
namespace {
// "https:", "mailto:", "ms-settings:", "shell:", "::{...}": a scheme has at least two characters, a
// drive has one. "\\server" alone is no path either: only the shell can show a computer.
bool isAddress(const std::wstring& s) {
    if (startsWithI(s, L"www.") || startsWithI(s, L"::")) return true;
    if (s.size() > 2 && startsWithI(s, L"\\\\") && s.find(L'\\', 2) == std::wstring::npos) return true;
    const auto letter = [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
    };
    size_t n = 0;
    while (n < s.size() &&
           (letter(s[n]) || (n && ((s[n] >= L'0' && s[n] <= L'9') || s[n] == L'+' || s[n] == L'-' || s[n] == L'.'))))
        ++n;
    return n >= 2 && n < s.size() && s[n] == L':';
}

bool exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool isFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

// The path as it is, or with ".exe" when it was left out.
bool existingPath(const std::wstring& path, std::wstring& found) {
    if (exists(path))
        found = path;
    else if (baseName(path).find(L'.') == std::wstring::npos && isFile(path + L".exe"))
        found = path + L".exe";
    else
        return false;
    return true;
}

bool searchFolders(const std::wstring& folders, const std::wstring& name, std::wstring& found) {
    for (const wchar_t* extension : {L".exe", L".com", L".bat", L".cmd"}) {   // (used only when the name has none)
        const DWORD need = SearchPathW(folders.c_str(), name.c_str(), extension, 0, nullptr, nullptr);
        if (!need) continue;
        std::wstring path(need, L'\0');
        const DWORD got = SearchPathW(folders.c_str(), name.c_str(), extension, need, path.data(), nullptr);
        if (!got || got >= need) continue;
        path.resize(got);
        if (!isFile(path)) continue;
        found = std::move(path);
        return true;
    }
    return false;
}

// Programs register themselves under "App Paths" so that they can be started by name alone.
bool registeredProgram(HKEY root, std::wstring name, std::wstring& found) {
    if (!haveDll(L"advapi32.dll")) return false;
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    std::wstring path;
    if (!regReadString(root, (L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + name).c_str(), L"", path))
        return false;
    path = trim(path);
    if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
    if (!isFullPath(path.c_str()) || !isFile(path)) return false;
    found = std::move(path);
    return true;
}

// The folders of the search path that name a place: an empty or relative entry means "wherever this
// program happens to be".
std::wstring searchPath() {
    std::wstring usable;
    for (const std::wstring& entry : split(expandEnv(L"%PATH%"), L';')) {
        const std::wstring folder = trim(entry);
        if (isFullPath(folder.c_str())) usable += folder + L";";
    }
    return usable;
}

bool programByName(const std::wstring& name, bool forAdministrator, std::wstring& found) {
    if (name.empty() || name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) return false;
    const std::wstring windows = windowsDir(), system = windows + L"\\System32";
    if (searchFolders(system + L";" + windows + L";" + system + L"\\wbem;" + system + L"\\WindowsPowerShell\\v1.0;" +
                          system + L"\\OpenSSH",
                      name, found))
        return true;
    if (registeredProgram(HKEY_LOCAL_MACHINE, name, found)) return true;
    if (forAdministrator) return false;
    return registeredProgram(HKEY_CURRENT_USER, name, found) || searchFolders(searchPath(), name, found);
}

bool findTarget(const std::wstring& name, bool forAdministrator, const std::wstring& folder, CommandTarget& out) {
    if (isAddress(name)) {
        out.file = name;
        out.address = true;
        return true;
    }
    if (isFullPath(name.c_str())) return existingPath(name, out.file);
    if (name.size() == 2 && name[1] == L':')
        return existingPath(name + L"\\", out.file);   // "D:" is meant as the drive, not as its current folder
    if (name.find_first_of(L"\\/") != std::wstring::npos)
        return isFullPath(folder.c_str()) && existingPath(folder + L"\\" + name, out.file);
    return programByName(name, forAdministrator, out.file);
}
}   // namespace

bool resolveCommand(const std::wstring& typed, bool forAdministrator, const std::wstring& folder, CommandTarget& out) {
    out = {};
    const std::wstring line = trim(typed);
    if (line.empty()) return false;
    if (line[0] == L'"') {
        const size_t end = line.find(L'"', 1);
        if (end != std::wstring::npos) out.arguments = trim(line.substr(end + 1));
        return findTarget(trim(line.substr(1, end == std::wstring::npos ? end : end - 1)), forAdministrator, folder,
                          out);
    }
    if (isAddress(line)) return findTarget(line, forAdministrator, folder, out);
    if (!isFullPath(line.c_str())) {
        const size_t end = line.find(L' ');
        if (end != std::wstring::npos) out.arguments = trim(line.substr(end));
        return findTarget(line.substr(0, end), forAdministrator, folder, out);
    }
    // A path without quotes may contain spaces, and what follows it may be arguments. The longest part
    // that exists is meant. (Windows itself takes the shortest: with "D:\My Tools\x.exe" it would
    // start a D:\My.exe that somebody put there.)
    for (size_t end = line.size(); end != std::wstring::npos && end > 0; end = line.rfind(L' ', end - 1)) {
        if (existingPath(trim(line.substr(0, end)), out.file)) {
            out.arguments = trim(line.substr(end));
            return true;
        }
        const DWORD err = GetLastError();
        // a server that is not there takes its time to say so, each time
        if (err == ERROR_BAD_NETPATH || err == ERROR_BAD_NET_NAME) return false;
    }
    return false;
}

// ================================================================ whose rights
namespace {
// Whether this copy has more rights than the programs the user starts. Where Windows gives the user
// only one set of rights (user account control switched off, the built-in Administrator account)
// it has not, although they are an administrator's.
bool aboveTheUser() {
    static const bool above = [] {
        if (!isElevated()) return false;
        if (!haveDll(L"advapi32.dll")) return true;   // (cannot tell: then nothing is passed on)
        Handle token;
        TOKEN_ELEVATION_TYPE type{};
        DWORD len = 0;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) ||
            !GetTokenInformation(token.get(), TokenElevationType, &type, sizeof(type), &len))
            return true;
        if (type != TokenElevationTypeDefault) return true;
        return tokenIntegrity(token.get()) >= Integrity::System;   // Windows' own account is nobody's at the keyboard
    }();
    return above;
}

// The rights the user's own programs run with, for when Explorer is not there to start one. An
// administrator has two tokens; programs that did not ask for administrator rights all carry the
// lesser one. A copy of it is taken from one of those that run now. Nothing when there is none:
// the user has signed in with one account and this copy runs as another.
Handle ordinaryToken() {
    Handle own;
    DWORD session = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, own.put()) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &session))
        return {};
    const UserOfToken me(own.get());
    if (!me.get()) return {};
    const Handle list(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!list) return {};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(list.get(), &entry); more; more = Process32NextW(list.get(), &entry)) {
        DWORD theirSession = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &theirSession) || theirSession != session) continue;
        const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        Handle token;
        if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY | TOKEN_DUPLICATE, token.put())) continue;
        TOKEN_ELEVATION_TYPE type{};
        DWORD len = 0;
        if (!GetTokenInformation(token.get(), TokenElevationType, &type, sizeof(type), &len) ||
            type != TokenElevationTypeLimited)
            continue;
        // Exactly that token: not one a program has cut down further for a sandbox, nor one that
        // carries the identity of a packaged app.
        DWORD level = 0;
        if (tokenIntegrity(token.get(), &level) == Integrity::Unknown || level != SECURITY_MANDATORY_MEDIUM_RID ||
            IsTokenRestricted(token.get()))
            continue;
        UINT32 packageChars = 0;
        if (GetPackageFullName(process.get(), &packageChars, nullptr) != APPMODEL_ERROR_NO_PACKAGE) continue;
        const UserOfToken they(token.get());
        if (!they.get() || !EqualSid(me.get(), they.get())) continue;
        Handle copy;
        if (DuplicateTokenEx(token.get(), MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, copy.put()))
            return copy;
    }
    return {};
}
}   // namespace

// ================================================================ the shell
namespace {
class Variant {
public:
    Variant() { VariantInit(&v_); }
    explicit Variant(long number) : Variant() {
        v_.vt = VT_I4;
        v_.lVal = number;
    }
    explicit Variant(const std::wstring& text) : Variant() {
        const BSTR copy = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
        if (!copy) throw std::bad_alloc();
        v_.vt = VT_BSTR;
        v_.bstrVal = copy;
    }
    ~Variant() { VariantClear(&v_); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    VARIANT get() const { return v_; }   // (for a call that only reads it)
    VARIANT* put() { return &v_; }
    BSTR text() const { return v_.vt == VT_BSTR ? v_.bstrVal : nullptr; }

private:
    VARIANT v_;
};

// SID_STopLevelBrowser
constexpr GUID kTopLevelBrowser = {0x4C96BE40, 0x915C, 0x11CF, {0x99, 0xD3, 0x00, 0xAA, 0x00, 0x4A, 0xE8, 0x37}};

// The automation object of the Explorer that shows the desktop. What is asked of it is done by
// Explorer, in its process and with the user's ordinary rights: the way Microsoft documents for
// starting an unelevated program from an elevated one. It also keeps shell extensions, which are
// other companies' code, out of this process. Needs COM on this thread.
HRESULT desktopShell(ComPtr<IShellDispatch2>& shell) {
    if (!haveDll(L"user32.dll") || !haveDll(L"oleaut32.dll") || !haveDll(L"ole32.dll")) return E_NOTIMPL;
    const HWND window = GetShellWindow();
    if (!window || IsHungAppWindow(window)) return E_NOINTERFACE;   // not running, or it would not answer
    ComPtr<IShellWindows> windows;
    HRESULT hr =
        CoCreateInstance(__uuidof(ShellWindows), nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(windows.GetAddressOf()));
    if (FAILED(hr)) return hr;
    Variant where(static_cast<long>(CSIDL_DESKTOP)), nothing;
    long handle = 0;
    ComPtr<IDispatch> desktop;
    hr = windows->FindWindowSW(where.put(), nothing.put(), SWC_DESKTOP, &handle, SWFO_NEEDDISPATCH,
                               desktop.GetAddressOf());
    if (hr != S_OK || !desktop) return FAILED(hr) ? hr : E_NOINTERFACE;
    ComPtr<IServiceProvider> services;
    if (FAILED(hr = desktop.As(&services))) return hr;
    ComPtr<IShellBrowser> browser;
    if (FAILED(hr = services->QueryService(kTopLevelBrowser, IID_PPV_ARGS(browser.GetAddressOf())))) return hr;
    ComPtr<IShellView> view;
    if (FAILED(hr = browser->QueryActiveShellView(view.GetAddressOf()))) return hr;
    ComPtr<IDispatch> background;
    if (FAILED(hr = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(background.GetAddressOf())))) return hr;
    ComPtr<IShellFolderViewDual> folderView;
    if (FAILED(hr = background.As(&folderView))) return hr;
    ComPtr<IDispatch> application;
    if (FAILED(hr = folderView->get_Application(application.GetAddressOf()))) return hr;
    if (!application) return E_NOINTERFACE;
    if (FAILED(hr = application.As(&shell))) return hr;
    // What Explorer starts may come to the front, as if this program, which the user is working in, had started it.
    DWORD explorer = 0;
    GetWindowThreadProcessId(window, &explorer);
    AllowSetForegroundWindow(explorer);
    return S_OK;
}

// Lets Explorer open something. When it finds that it cannot, it tells the user itself.
HRESULT openThroughExplorer(const CommandTarget& t, const std::wstring& folder) {
    const ShellApartment com;
    ComPtr<IShellDispatch2> shell;
    if (const HRESULT hr = desktopShell(shell); FAILED(hr)) return hr;
    const Variant file(t.file), arguments(t.arguments), where(folder), verb, show(static_cast<long>(SW_SHOWNORMAL));
    return shell->ShellExecute(file.text(), arguments.get(), where.get(), verb.get(), show.get());
}

const wchar_t kDeclined[] = L"The administrator prompt was declined.";
const wchar_t kNoShell[] = L"The Windows shell is not available.";
const wchar_t kNotFromRescue[] = L"Documents, folders and web addresses can be opened after returning to your desktop.";

LaunchResult couldNotStart(const CommandTarget& t, DWORD err) {
    if (err == ERROR_CANCELLED) return {LaunchFailure::Declined, err, kDeclined};
    return {LaunchFailure::Other, err, L"Could not start " + baseName(t.file) + L": " + errorMessage(err)};
}

// Lets the shell's code in this process open something, with this program's rights. The shell may load
// extensions of other companies here to do it. In a copy with administrator rights it comes to this
// only for a document or address that the user asked to open with those rights.
LaunchResult openInProcess(const CommandTarget& t, const std::wstring& folder) {
    if (!haveDll(L"shell32.dll")) return {LaunchFailure::NoShell, ERROR_MOD_NOT_FOUND, kNoShell};
    const ShellApartment com;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    // (for a program that insists on administrator rights: Windows asks about it here, too)
    sei.hwnd = elevationOwner();
    sei.lpFile = t.file.c_str();
    sei.lpParameters = t.arguments.empty() ? nullptr : t.arguments.c_str();
    sei.lpDirectory = folder.empty() ? nullptr : folder.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) return {};
    return couldNotStart(t, GetLastError());
}

// The same with administrator rights, after Windows has asked the person at the screen.
LaunchResult openAsAdministrator(const CommandTarget& t, const std::wstring& folder) {
    if (!haveDll(L"shell32.dll")) return {LaunchFailure::NoShell, ERROR_MOD_NOT_FOUND, kNoShell};
    AdministratorStart how;
    how.file = t.file.c_str();
    how.arguments = t.arguments.empty() ? nullptr : t.arguments.c_str();
    how.folder = folder.empty() ? nullptr : folder.c_str();
    const DWORD err = startAsAdministrator(how);
    return err == ERROR_SUCCESS ? LaunchResult{} : couldNotStart(t, err);
}

DWORD startDirectly(const CommandTarget& t, const std::wstring& folder, std::wstring desktop, HANDLE token) {
    std::wstring line = L"\"" + t.file + L"\"";
    if (!t.arguments.empty()) line += L" " + t.arguments;
    ProgramStart how;
    how.program = t.file.c_str();
    how.commandLine = line.data();
    how.folder = folder.empty() ? nullptr : folder.c_str();
    how.desktop = desktop.empty() ? nullptr : desktop.data();
    return startProgramAs(token, how);
}

bool isProgram(const CommandTarget& t) {
    return !t.address && (endsWithI(t.file, L".exe") || endsWithI(t.file, L".com"));
}

// With this program's own rights, which are the ones that were asked for.
LaunchResult startWithOwnRights(const CommandTarget& t, const std::wstring& folder) {
    const std::wstring desktop = desktopForPrograms();
    if (!t.address) {
        const DWORD err = startDirectly(t, folder, desktop, nullptr);
        if (err == ERROR_SUCCESS) return {};
        if (!desktop.empty() && isProgram(t)) return couldNotStart(t, err);
    }
    if (!desktop.empty()) return {LaunchFailure::NoShell, 0, kNotFromRescue};
    // What the kernel cannot start by itself - documents, folders, addresses, a program that insists
    // on administrator rights - is handed to the shell.
    return openInProcess(t, folder);
}

LaunchResult startAsUser(const CommandTarget& t, const std::wstring& folder) {
    if (!aboveTheUser()) return startWithOwnRights(t, folder);
    // (On the rescue screen Explorer may be the very program that hangs: it is not asked there.)
    const std::wstring desktop = desktopForPrograms();
    if (desktop.empty() && SUCCEEDED(openThroughExplorer(t, folder))) return {};
    if (isProgram(t)) {
        if (const Handle token = ordinaryToken()) {
            enablePrivilege(SE_IMPERSONATE_NAME);
            const DWORD err = startDirectly(t, folder, desktop, token.get());
            return err == ERROR_SUCCESS ? LaunchResult{} : couldNotStart(t, err);
        }
    }
    if (!desktop.empty()) return {LaunchFailure::NoShell, 0, kNotFromRescue};
    return {LaunchFailure::NoShell, 0,
            L"Task Warden runs as administrator, and Explorer, which opens things with your ordinary rights, is not "
            L"running or does not answer. "
            L"Start Explorer first, or run this as administrator."};
}
}   // namespace

// ================================================================ what the user asked for
namespace launch {

LaunchResult run(const std::wstring& commandLine, LaunchRights rights, const std::wstring& folder) {
    const std::wstring typed = trim(expandEnv(commandLine));
    if (typed.empty()) return {LaunchFailure::Nothing, 0, L"There is nothing to run."};
    const bool administrator = rights == LaunchRights::Administrator;
    CommandTarget target;
    if (!resolveCommand(typed, administrator, folder, target)) {
        return {LaunchFailure::NotFound, ERROR_FILE_NOT_FOUND,
                administrator ? L"Windows cannot find \"" + typed +
                                    L"\" where only administrators can put a program. Give its full path."
                              : L"Windows cannot find \"" + typed + L"\". Check the name, or give the full path."};
    }
    if (!administrator) return startAsUser(target, folder);
    if (isElevated()) return startWithOwnRights(target, folder);
    if (!windowDesktop().empty())
        return {LaunchFailure::NoShell, 0, L"Return to your desktop to start a program as administrator."};
    return openAsAdministrator(target, folder);
}

LaunchResult systemTool(const std::wstring& name, const std::wstring& arguments) {
    const std::wstring system = windowsDir() + L"\\System32";
    CommandTarget tool;
    tool.file = system + L"\\" + name;
    tool.arguments = arguments;
    const bool plainName = !name.empty() && name.find_first_of(L"\\/:") == std::wstring::npos;
    if (!plainName || !isFile(tool.file))
        return {LaunchFailure::NotFound, ERROR_FILE_NOT_FOUND, L"This Windows has no \"" + name + L"\"."};
    if (endsWithI(name, L".msc")) {   // (by its viewer: what else might be registered for such files is not asked)
        tool.arguments = L"\"" + tool.file + L"\"" + (arguments.empty() ? L"" : L" ") + arguments;
        tool.file = system + L"\\mmc.exe";
    }
    return startAsUser(tool, system);
}

LaunchResult openAddress(const std::wstring& address) {
    if (!startsWithI(address, L"https://") && !startsWithI(address, L"http://"))
        return {LaunchFailure::NotFound, 0, L"This is not a web address."};
    CommandTarget target;
    target.file = address;
    target.address = true;
    return startAsUser(target, L"");
}

LaunchResult showInFolder(const std::wstring& path) {
    if (path.empty()) return {LaunchFailure::Nothing, 0, L"There is no file to show."};
    if (!windowDesktop().empty()) return {LaunchFailure::NoShell, 0, kNotFromRescue};
    // Explorer is asked by its command line: that needs none of its code in this process. The path
    // comes from other programs: it goes there only when it is a full path to something that
    // exists, which also means that there is no quotation mark in it.
    CommandTarget explorer;
    explorer.file = windowsDir() + L"\\explorer.exe";
    const std::wstring folder = dirName(path);
    if (isFullPath(path.c_str()) && exists(path))
        explorer.arguments = L"/select,\"" + path + L"\"";
    else if (isFullPath(folder.c_str()) && exists(folder))
        explorer.arguments = L"\"" + folder + L"\"";
    else
        return {LaunchFailure::NotFound, ERROR_FILE_NOT_FOUND,
                L"The file could not be found, nor the folder it was in."};
    return startAsUser(explorer, L"");
}

LaunchResult showProperties(const std::wstring& path, HWND owner) {
    if (path.empty()) return {LaunchFailure::Nothing, 0, L"There is no file to show."};
    if (!windowDesktop().empty()) return {LaunchFailure::NoShell, 0, kNotFromRescue};
    if (!isFullPath(path.c_str()) || !exists(path))
        return {LaunchFailure::NotFound, ERROR_FILE_NOT_FOUND, L"The file could not be found."};
    const ShellApartment com;
    ComPtr<IShellDispatch2> shell;
    if (SUCCEEDED(desktopShell(shell))) {
        std::wstring folderPath = dirName(path);
        if (folderPath.size() == 2) folderPath += L"\\";   // "C:" is wherever that drive was left, "C:\" is its root
        const Variant folderName(folderPath), fileName(baseName(path)), verb(std::wstring(L"properties"));
        ComPtr<Folder> folder;
        ComPtr<FolderItem> item;
        if (SUCCEEDED(shell->NameSpace(folderName.get(), folder.GetAddressOf())) && folder &&
            SUCCEEDED(folder->ParseName(fileName.text(), item.GetAddressOf())) && item &&
            SUCCEEDED(item->InvokeVerb(verb.get())))
            return {};
    }
    if (aboveTheUser())
        return {LaunchFailure::NoShell, 0,
                L"Task Warden runs as administrator, and Explorer, which shows file properties with your ordinary "
                L"rights, is not running or does not answer."};
    // Without Explorer the property sheet is made here, with this program's rights, which are the
    // user's ordinary ones. That lets shell extensions into this process, as openInProcess() can.
    if (!haveDll(L"shell32.dll")) return {LaunchFailure::NoShell, ERROR_MOD_NOT_FOUND, kNoShell};
    if (SHObjectProperties(owner, SHOP_FILEPATH, path.c_str(), nullptr)) return {};
    return {LaunchFailure::Other, 0, L"Windows could not show the properties of " + path + L"."};
}

LaunchResult restartAsAdministrator(const std::wstring& arguments) {
    CommandTarget self;
    self.file = exePath();
    self.arguments = arguments;
    if (!isFullPath(self.file.c_str()))
        return {LaunchFailure::NotFound, ERROR_FILE_NOT_FOUND,
                L"Windows does not say where Task Warden's own program file is."};
    return openAsAdministrator(self, L"");
}

}   // namespace launch

std::wstring urlEncode(std::wstring_view text) {
    std::wstring out;
    for (const char c : narrow(text)) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                           c == '_' || c == '.' || c == '~';
        if (plain)
            out.push_back(static_cast<wchar_t>(c));
        else if (c == ' ')
            out.push_back(L'+');
        else
            out += format(L"%%%02X", static_cast<unsigned>(static_cast<unsigned char>(c)));
    }
    return out;
}

}   // namespace tw
