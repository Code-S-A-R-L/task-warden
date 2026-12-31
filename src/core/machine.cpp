#include "core/machine.h"

#include "core/seams.h"

namespace tw {

constinit SetOnce<const Machine*> seam::machine;

namespace {

const wchar_t kWindowsKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion";
const wchar_t kProfilesKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList";

class ThisComputer final : public Machine {};

// A folder that Windows keeps in the machine's part of the registry, which takes administrator rights
// to change. Never from the environment: a copy that runs with administrator rights has that from
// whoever started it. The value may spell the path with a variable; the two that are used there are
// filled in from what the kernel says. Empty when there is no such value, or not a plain path.
std::wstring machineFolder(const wchar_t* key, const wchar_t* value) {
    std::wstring path;
    if (!haveDll(L"advapi32.dll")) return {};
    if (!regReadStringRaw(HKEY_LOCAL_MACHINE, key, value, path, KEY_WOW64_64KEY)) return {};
    const std::pair<std::wstring_view, std::wstring> known[] = {{L"%SystemDrive%", windowsDir().substr(0, 2)},
                                                                {L"%SystemRoot%", windowsDir()}};
    for (const auto& [name, meaning] : known)
        if (startsWithI(path, name)) path = meaning + path.substr(name.size());
    while (path.size() > 3 && path.back() == L'\\')
        path.pop_back();
    const bool plain = path.size() > 3 && iswalpha(path[0]) && path[1] == L':' && path[2] == L'\\' &&
                       path.find_first_of(L"%/\"") == std::wstring::npos;
    return plain ? path : std::wstring();
}

}   // namespace

RegPath Machine::machineKey(std::wstring_view sub) const {
    return {HKEY_LOCAL_MACHINE, std::wstring(sub), KEY_WOW64_64KEY};
}
RegPath Machine::userKey(std::wstring_view sub) const {
    return {HKEY_CURRENT_USER, std::wstring(sub), 0};
}

std::wstring Machine::programFiles() const {
    const std::wstring programs = machineFolder(kWindowsKey, L"ProgramFilesDir");
    return programs.empty() ? windowsDir().substr(0, 3) + L"Program Files" : programs;
}

std::wstring Machine::startMenu() const {
    const std::wstring data = machineFolder(kProfilesKey, L"ProgramData");
    return data.empty() ? data : data + L"\\Microsoft\\Windows\\Start Menu\\Programs";
}

std::wstring Machine::sharedData() const {
    return machineFolder(kProfilesKey, L"ProgramData");
}

const Machine& thisMachine() {
    static const ThisComputer real{};
    const Machine* const other = seam::machine.get();
    return other ? *other : real;
}

namespace reg {

RegPath machineKey(std::wstring_view sub) {
    return thisMachine().machineKey(sub);
}
RegPath userKey(std::wstring_view sub) {
    return thisMachine().userKey(sub);
}

}   // namespace reg

}   // namespace tw
