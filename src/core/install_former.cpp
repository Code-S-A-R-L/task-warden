#include "core/install_former.h"

#include "core/fileinfo.h"
#include "core/install_files.h"
#include "core/install_shortcut.h"
#include "core/machine.h"

namespace tw {

using namespace reg;

namespace {

RegPath formerAppsKey() {
    return machineKey(std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") +
                      product::kFormerName);
}

// What the entry under Apps and the program file have to say for this to be the real one; the first
// thing that is different, or nothing.
std::wstring doubtAbout(const FormerInstall& f) {
    const std::wstring_view name = product::kFormerName;
    std::wstring shown, publisher, location, uninstall;
    readStringAsWritten(formerAppsKey(), L"DisplayName", shown);
    readStringAsWritten(formerAppsKey(), L"Publisher", publisher);
    readStringAsWritten(formerAppsKey(), L"InstallLocation", location);
    readStringAsWritten(formerAppsKey(), L"UninstallString", uninstall);
    if (shown != name || publisher != name) return L"its entry under Apps is not the one this program made";
    if (!equalsI(location, f.dir) || !equalsI(uninstall, L"\"" + f.gui + L"\" --uninstall"))
        return L"its entry under Apps is for another folder or another program";
    VersionInfo v;
    if (!programExists(f.gui) || !readVersionInfo(f.gui, v))
        return baseName(f.gui) + L" is not there, or does not say what it is";
    if (v.productName != name || v.company != name || v.description != name ||
        !equalsI(v.originalName, product::kFormerGuiExe))
        return baseName(f.gui) + L" says it is another program";
    if (!programExists(f.cli)) return std::wstring(product::kFormerCliExe) + L" is not beside " + baseName(f.gui);
    return {};
}

}   // namespace

FormerInstall findFormerInstall(const std::wstring& dir) {
    FormerInstall f;
    f.dir = dir;
    f.gui = dir + L"\\" + product::kFormerGuiExe;
    f.cli = dir + L"\\" + product::kFormerCliExe;
    f.found = keyExists(formerAppsKey()) || programExists(f.gui);
    if (!f.found) return f;
    f.doubt = doubtAbout(f);
    f.ours = f.doubt.empty();
    return f;
}

void removeFormerInstall(const FormerInstall& former, const std::wstring& startMenu, std::vector<std::wstring>& log) {
    if (!former.ours) return;
    const std::wstring name = product::kFormerName;
    // The shortcut first: what it starts can be read while the file is still there, and it goes
    // only if that is the file.
    const std::wstring shortcut = startMenu + L"\\" + name + L".lnk";
    if (!startMenu.empty() && programExists(shortcut)) {
        if (!equalsI(shortcutTarget(shortcut), former.gui))
            log.push_back(L"the shortcut " + shortcut +
                          L" is not known to start the former installation, and was left alone");
        else if (!DeleteFileW(shortcut.c_str()))
            log.push_back(L"the shortcut " + shortcut + L" could not be deleted: " + errorMessage(GetLastError()));
    }

    const std::initializer_list<const wchar_t*> names = {product::kFormerCliExe, product::kFormerGuiExe};
    sweepAside(former.dir, names);
    bool atRestart = false;
    std::wstring left;
    const auto note = [&](Removal how, const std::wstring& what) {
        atRestart = atRestart || how == Removal::AtRestart;
        if (how == Removal::Failed) left += (left.empty() ? L"" : L", ") + what;
    };
    note(removeProgramFile(former.cli), former.cli);
    note(removeProgramFile(former.gui), former.gui);
    const Removal folder = removeProgramFolder(former.dir, names);
    note(folder, former.dir);
    const LONG rc = deleteKey(formerAppsKey());

    std::wstring line = L"the installation under the former name (" + name + L") is removed";
    if (atRestart) line += L"; a file that was in use goes when Windows next restarts";
    if (folder == Removal::NotOurs) line += L"; its folder holds other files and was left: " + former.dir;
    if (rc != ERROR_SUCCESS) line += L"; its entry under Apps could not be deleted: " + errorMessage((DWORD)rc);
    if (!left.empty()) line += L"; could not be deleted: " + left;
    log.push_back(line);
}

}   // namespace tw
