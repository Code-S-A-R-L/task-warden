// Tests for core/startup: the programs that start by themselves, and switching an entry off and on.
//
// All of it happens in the test sandbox (hooks/core_sandbox.h): the registry keys are the sandbox's own,
// the Startup folders are "Startup\User" and "Startup\Machine" in its folder, and of the Task
// Scheduler only a folder that does not exist is looked at. None of the entries made here can ever
// start anything, whatever becomes of this program.
#include "harness.h"
#include "samples.h"

#include "core/startup.h"
#include "core/startup_parse.h"

#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>

using namespace tests;
using namespace samples;
using Microsoft::WRL::ComPtr;

namespace {

using Source = StartupItem::Source;

#define TW_CURRENT_VERSION L"Software\\Microsoft\\Windows\\CurrentVersion\\"
constexpr wchar_t kRun[] = TW_CURRENT_VERSION L"Run";
constexpr wchar_t kRunOnce[] = TW_CURRENT_VERSION L"RunOnce";
constexpr wchar_t kRunOnceEx[] = TW_CURRENT_VERSION L"RunOnceEx\\0001";
constexpr wchar_t kPolicyRun[] = TW_CURRENT_VERSION L"Policies\\Explorer\\Run";
constexpr wchar_t kRunWow[] = L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kApprovedRun[] = TW_CURRENT_VERSION L"Explorer\\StartupApproved\\Run";
constexpr wchar_t kApprovedRun32[] = TW_CURRENT_VERSION L"Explorer\\StartupApproved\\Run32";
constexpr wchar_t kApprovedFolder[] = TW_CURRENT_VERSION L"Explorer\\StartupApproved\\StartupFolder";
constexpr wchar_t kAppPaths[] = TW_CURRENT_VERSION L"App Paths\\";
constexpr wchar_t kMachineEnvironment[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
constexpr wchar_t kPackagedApps[] =
    L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";

// ---------------------------------------------------------------- the sandbox's registry
// The user's half and the machine's. Written to directly, as an installer would; so every write
// makes sure once more that it goes into the sandbox.
RegPath place(bool machine, const std::wstring& key) {
    Sandbox::get();
    RegPath p = machine ? reg::machineKey(key) : reg::userKey(key);
    if (p.root != HKEY_CURRENT_USER || !p.path.starts_with(L"Software\\TaskWardenTest\\"))
        abandon(L"this key is not in the sandbox: " + p.path);
    return p;
}
void put(const RegPath& key, const std::wstring& name, DWORD type, const void* data, size_t bytes) {
    const LSTATUS rc = RegSetKeyValueW(key.root, key.path.c_str(), name.c_str(), type, data, static_cast<DWORD>(bytes));
    if (rc != ERROR_SUCCESS)
        abandon(L"cannot write " + key.path + L"\\" + name + L": " + errorMessage(static_cast<DWORD>(rc)));
}
void putText(const RegPath& key, const std::wstring& name, const std::wstring& text, DWORD type = REG_SZ) {
    put(key, name, type, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
}

// Nothing: there is no such value. A value of any length is read whole.
std::optional<Bytes> binary(const RegPath& key, const std::wstring& name) {
    DWORD size = 0;
    LSTATUS rc = RegGetValueW(key.root, key.path.c_str(), name.c_str(), RRF_RT_ANY, nullptr, nullptr, &size);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return std::nullopt;
    Bytes data(size + 1);
    size = static_cast<DWORD>(data.size());
    if (rc == ERROR_SUCCESS)
        rc = RegGetValueW(key.root, key.path.c_str(), name.c_str(), RRF_RT_ANY, nullptr, data.data(), &size);
    if (rc != ERROR_SUCCESS)
        abandon(L"cannot read " + key.path + L"\\" + name + L": " + errorMessage(static_cast<DWORD>(rc)));
    data.resize(size);
    return data;
}
std::wstring hex(const std::optional<Bytes>& data) {
    if (!data) return L"(no value)";
    std::wstring s;
    for (const u8 v : *data)
        s += format(L"%02X ", v);
    return s.empty() ? L"(an empty value)" : s;
}

// Every case begins with nothing registered.
void clearRegistry() {
    for (const bool machine : {false, true})
        RegDeleteTreeW(HKEY_CURRENT_USER, place(machine, L"Software").path.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, place(true, L"SYSTEM").path.c_str());
}

const StartupItem* find(const std::vector<StartupItem>& items, Source source, const std::wstring& valueName,
                        bool machine = false) {
    const auto it = std::find_if(items.begin(), items.end(), [&](const StartupItem& i) {
        return i.source == source && i.allUsers == machine && i.valueName == valueName;
    });
    return it == items.end() ? nullptr : &*it;
}

// 12 bytes: 02 and nothing else when enabled; 03 and the time of the change when disabled.
bool wellFormed(const std::optional<Bytes>& value, bool enabled) {
    if (!value || value->size() != 12) return false;
    const Bytes& d = *value;
    u64 time = 0;
    memcpy(&time, &d[4], sizeof(time));
    if (d[0] != (enabled ? 0x02 : 0x03) || d[1] || d[2] || d[3]) return false;
    if (enabled) return time == 0;
    const i64 age = static_cast<i64>(nowFileTime() - time);
    return age > -10'000'000 && age < 10ll * 60 * 10'000'000;   // written by this run, give or take a clock that is set
}

// ---------------------------------------------------------------- nothing of the real machine
void testIsolation() {
    clearRegistry();
    const auto items = enumStartupItems();
    expect(items.empty(), L"an empty sandbox has no entries: none of the computer's own is seen",
           format(L"%zu entries, the first is ", items.size()) +
               (items.empty() ? L"" : items[0].location + L" " + items[0].name));
    CHECK(enumStartupItemsAndWindowsTasks().empty() && enumAllScheduledTasks().empty());
    CHECK(!setStartupEnabled(StartupItemId{}, false).empty());   // an item nobody listed
}

// ---------------------------------------------------------------- switching off and on
// Off and on through the program, looking each time at what was written and at what is listed then;
// after that, values that Task Manager and others leave behind.
void checkSwitching(const wchar_t* what, Source source, const std::wstring& name, bool machine,
                    const wchar_t* approvedKey) {
    const RegPath approved = place(machine, approvedKey);
    const auto listed = [&](const std::wstring& when, bool enabled,
                            const std::source_location& at = std::source_location::current()) {
        const auto items = enumStartupItems();
        const StartupItem* it = find(items, source, name, machine);
        return expect(it && it->enabled == enabled,
                      std::wstring(what) + L": " + when + (enabled ? L" it is on" : L" it is off"),
                      it ? L"" : L"it is not listed", at);
    };
    const auto items = enumStartupItems();
    const StartupItem* it = find(items, source, name, machine);
    if (!expect(it && it->enabled && it->canToggle, std::wstring(what) + L": it is listed, on, and can be switched",
                it ? L"" : L"it is not listed"))
        return;
    CHECK(it->needsElevation == (machine && !isElevated()));

    std::wstring error = setStartupEnabled(*it, false);
    auto value = binary(approved, name);
    expect(error.empty() && wellFormed(value, false), std::wstring(what) + L": switching it off writes 03 and the time",
           error + hex(value));
    listed(L"afterwards", false);
    error = setStartupEnabled(*it, true);
    value = binary(approved, name);
    expect(error.empty() && wellFormed(value, true),
           std::wstring(what) + L": switching it on writes 02 and nothing else", error + hex(value));
    listed(L"afterwards", true);

    const struct {
        const wchar_t* when;
        DWORD type;
        Bytes data;
        bool enabled;
    } foreign[] = {{L"with 07", REG_BINARY, {7, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8}, false},
                   {L"with 06", REG_BINARY, {6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, true},
                   {L"with 03 and no time", REG_BINARY, {3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, false},
                   {L"with an empty value", REG_BINARY, {}, true},
                   {L"with a single 03", REG_BINARY, {3}, false},
                   {L"with a text", REG_SZ, {'3', 0, 0, 0}, true},
                   {L"with a number", REG_DWORD, {3, 0, 0, 0}, true}};
    for (const auto& f : foreign) {
        put(approved, name, f.type, f.data.data(), f.data.size());
        listed(f.when, f.enabled);
    }
    CHECK(RegDeleteKeyValueW(approved.root, approved.path.c_str(), name.c_str()) == ERROR_SUCCESS);
    listed(L"without a value", true);
}

void testRunKeys() {
    clearRegistry();
    const std::wstring name = std::wstring(kPrefix) + L"entry", command = L"cmd.exe /c rem nothing";
    const struct {
        const wchar_t *what, *key, *approved;
        bool machine, wow64;
    } places[] = {{L"Run of the user", kRun, kApprovedRun, false, false},
                  {L"Run of the machine", kRun, kApprovedRun, true, false},
                  {L"32-bit Run of the machine", kRunWow, kApprovedRun32, true, true}};
    for (const auto& p : places) {
        clearRegistry();
        putText(place(p.machine, p.key), name, command);
        const auto items = enumStartupItems();
        const StartupItem* it = find(items, Source::RegistryRun, name, p.machine);
        if (expect(it && items.size() == 1, std::wstring(p.what) + L": the entry is listed, and no other",
                   format(L"%zu entries", items.size())))
            expect(it->name == name && it->command == command &&
                       equalsI(it->imagePath, windowsDir() + L"\\System32\\cmd.exe") && it->wow64 == p.wow64 &&
                       it->keyPath == p.key &&
                       it->location == std::wstring(p.machine ? L"HKLM\\" : L"HKCU\\") + p.key && it->account.empty() &&
                       !it->partOfWindows,
                   std::wstring(p.what) + L": with all that is known of it",
                   it->location + L" | " + it->command + L" | " + it->imagePath);
        checkSwitching(p.what, Source::RegistryRun, name, p.machine, p.approved);
    }

    // An entry that has gone since it was listed is not switched: the switch would wait for the next
    // program that takes the name.
    const auto items = enumStartupItems();
    const StartupItem* it = find(items, Source::RegistryRun, name, true);
    if (!CHECK(it)) return;
    CHECK(RegDeleteKeyValueW(HKEY_CURRENT_USER, place(true, kRunWow).path.c_str(), name.c_str()) == ERROR_SUCCESS);
    const std::wstring error = setStartupEnabled(*it, false);
    const auto value = binary(place(true, kApprovedRun32), name);
    expect(!error.empty() && !value, L"an entry that has gone is not switched off", error + L" " + hex(value));
}

// Entries for which Windows has no switch.
void testUnswitchable() {
    clearRegistry();
    const std::wstring name = std::wstring(kPrefix) + L"entry";
    const struct {
        const wchar_t *what, *key;
        Source source;
        bool machine;
    } places[] = {{L"RunOnce of the user", kRunOnce, Source::RegistryRunOnce, false},
                  {L"RunOnce of the machine", kRunOnce, Source::RegistryRunOnce, true},
                  {L"RunOnceEx of the machine", kRunOnceEx, Source::RegistryRunOnce, true},
                  {L"a policy of the machine", kPolicyRun, Source::RegistryRun, true}};
    for (const auto& p : places) {
        clearRegistry();
        putText(place(p.machine, p.key), name, L"cmd.exe /c rem nothing");
        const auto items = enumStartupItems();
        const StartupItem* it = find(items, p.source, name, p.machine);
        if (!expect(it && it->enabled && !it->canToggle, std::wstring(p.what) + L": it is listed, on, without a switch",
                    it ? it->location : L"it is not listed"))
            continue;
        const std::wstring error = setStartupEnabled(*it, false);
        expect(!error.empty() && !binary(place(p.machine, kApprovedRun), name) &&
                   !binary(place(p.machine, kApprovedRun32), name),
               std::wstring(p.what) + L": switching it off is refused, and nothing is written", error);
    }
    // Packaged apps: listed by the state Windows keeps for them.
    clearRegistry();
    const std::wstring package = std::wstring(kPackagedApps) + L"\\Example.App_abcdefgh12345\\";
    const DWORD states[] = {0, 1, 2, 3, 4, 99};
    for (const DWORD state : states)
        put(place(false, package + format(L"Task%lu", state)), L"State", REG_DWORD, &state, sizeof(state));
    const auto items = enumStartupItems();
    CHECK(items.size() == 5);   // (there is no state 99)
    for (const DWORD state : {DWORD(0), DWORD(1), DWORD(2), DWORD(3), DWORD(4)}) {
        const StartupItem* it = find(items, Source::PackagedApp, format(L"Task%lu", state));
        expect(it && !it->canToggle && it->enabled == (state == 2 || state == 4) &&
                   containsI(it->name, L"Example.App") && !setStartupEnabled(*it, true).empty(),
               format(L"a packaged app in state %lu", state));
    }
}

// ---------------------------------------------------------------- which program a command line names
void testCommands() {
    clearRegistry();
    const TempFolder folder(L"startup dir with spaces");
    const std::wstring dir = folder.path(), tool = folder.file(L"my tool.exe"),
                       onPath = folder.file(L"TaskWardenTest_onpath.exe"),
                       registered = folder.file(L"registered elsewhere.exe");
    for (const std::wstring& file : {tool, onPath, registered})
        writeFile(file, "not a program: it is only looked for");
    putText(place(true, kMachineEnvironment), L"Path",
            L"\\\\taskwarden-no-such-host\\bin;\"" + dir + L"\";;%SystemRoot%", REG_EXPAND_SZ);
    putText(place(true, std::wstring(kAppPaths) + L"TaskWardenTest_apppath.exe"), L"", L"\"" + registered + L"\"");
    const std::wstring sys = windowsDir() + L"\\System32", longTail(40000, L'x');

    struct Case {
        const wchar_t* id;
        std::wstring command, program;
        DWORD type = REG_SZ;
    };
    const std::vector<Case> cases = {
        {L"bare name", L"cmd.exe /c rem", sys + L"\\cmd.exe"},
        {L"bare name without extension", L"cmd /c rem", sys + L"\\cmd.exe"},
        {L"bare name on the PATH", L"TaskWardenTest_onpath --flag", onPath},
        {L"bare name under App Paths", L"TaskWardenTest_apppath.exe", registered},
        {L"quoted path", L"\"" + sys + L"\\cmd.exe\" /c rem", sys + L"\\cmd.exe"},
        {L"variable to be filled in", L"%SystemRoot%\\System32\\cmd.exe /c rem", sys + L"\\cmd.exe", REG_EXPAND_SZ},
        {L"variable in a plain text", L"\"%windir%\\System32\\cmd.exe\" /c rem", sys + L"\\cmd.exe"},
        {L"blanks, not quoted", tool + L" -arg one two", tool},
        {L"blanks, no extension", dir + L"\\my tool -arg", tool},
        {L"blanks, nothing else", tool, tool},
        {L"a program that runs others", L"rundll32.exe shell32.dll,Control_RunDLL desk.cpl", sys + L"\\rundll32.exe"},
        {L"a shell that starts another", L"cmd /c start \"\" \"C:\\x y\\z.exe\"", sys + L"\\cmd.exe"},
        {L"gone, quoted", L"\"C:\\No Such Dir\\gone.exe\" /x", L"C:\\No Such Dir\\gone.exe"},
        {L"gone, not quoted", L"C:\\No Such Dir\\gone.exe /x --y", L"C:\\No Such Dir\\gone.exe"},
        {L"gone, bare name", L"TaskWardenTest_no_such_program --flag", L""},
        {L"on a computer that is not there", L"\\\\taskwarden-no-such-host\\share\\tool.exe /x",
         L"\\\\taskwarden-no-such-host\\share\\tool.exe"},
        {L"quote never closed", L"\"C:\\No Such Dir\\gone.exe /x", L"C:\\No Such Dir\\gone.exe /x"},
        {L"relative path", L"..\\tool.exe", L""},
        {L"very long", L"\"" + sys + L"\\cmd.exe\" " + longTail, sys + L"\\cmd.exe"},
        {L"very long, one word", longTail, L""},
        {L"many blanks", L"C:" + std::wstring(5000, L' ') + L"x", L""},
        {L"only signs", L"\"\" | < > * ?", L""},
        {L"percent signs", L"%%%x% %", L""},
    };
    for (const auto& c : cases)
        putText(place(false, kRun), c.id, c.command, c.type);
    // Values that are no entries, or are not what they should be.
    put(place(false, kRun), L"not a text", REG_BINARY, L"cmd.exe", 16);
    putText(place(false, kRun), L"blank", L" \t ");
    putText(place(false, kRun), L"", L"cmd.exe");   // the default value
    put(place(false, kRun), L"no end mark", REG_SZ, L"cmd.exe /c rem!", 14 * sizeof(wchar_t));
    put(place(false, kRun), L"odd length", REG_SZ, L"cmd.exe", 13);
    const auto items = enumStartupItems();
    for (const auto& c : cases) {
        const StartupItem* it = find(items, Source::RegistryRun, c.id);
        expect(it && equalsI(it->imagePath, c.program) && it->command == c.command,
               std::wstring(L"the program of: ") + c.id,
               it ? L"\"" + it->imagePath + L"\", wanted \"" + c.program + L"\"" : std::wstring(L"it is not listed"));
    }
    CHECK(!find(items, Source::RegistryRun, L"not a text") && !find(items, Source::RegistryRun, L"blank") &&
          !find(items, Source::RegistryRun, L""));
    const StartupItem *endless = find(items, Source::RegistryRun, L"no end mark"),
                      *odd = find(items, Source::RegistryRun, L"odd length");
    CHECK(endless && endless->command == L"cmd.exe /c rem");
    CHECK(odd && odd->command == L"cmd.ex");
}

// ---------------------------------------------------------------- the Startup folders
std::wstring startupFolder(bool machine) {
    const std::wstring root = Sandbox::get().folder() + L"\\Startup", dir = root + (machine ? L"\\Machine" : L"\\User");
    CreateDirectoryW(root.c_str(), nullptr);
    removeTree(dir);
    if (!CreateDirectoryW(dir.c_str(), nullptr))
        abandon(L"cannot create " + dir + L": " + errorMessage(GetLastError()));
    return dir;
}

void testFolders() {
    clearRegistry();
    const std::wstring name = std::wstring(kPrefix) + L"shortcut", file = name + L".lnk",
                       target = L"C:\\No Such Dir\\\u043F\u0440\u043E\u0433\u0440\u0430\u043C\u043C\u0430.exe";
    for (const bool machine : {false, true}) {
        const std::wstring dir = startupFolder(machine),
                           what = machine ? L"the Startup folder of all users" : L"the Startup folder of the user";
        startupFolder(!machine);
        writeFile(dir + L"\\" + file, shortcut(target, L"/c rem \"a b\""));
        writeFile(dir + L"\\desktop.ini", "[not an entry]");
        writeFile(dir + L"\\a script.cmd", "rem never started");
        CreateDirectoryW((dir + L"\\a folder").c_str(), nullptr);
        const auto items = enumStartupItems();
        expect(items.size() == 2, what + L": two entries, without desktop.ini and folders",
               format(L"%zu entries", items.size()));
        const StartupItem *it = find(items, Source::StartupFolder, file, machine),
                          *script = find(items, Source::StartupFolder, L"a script.cmd", machine);
        if (expect(it != nullptr, what + L": the shortcut is listed"))
            expect(it->name == name && it->imagePath == target &&
                       it->command == L"\"" + target + L"\" /c rem \"a b\"" && equalsI(it->keyPath, dir),
                   what + L": with what it starts", it->command);
        if (CHECK(script))
            CHECK(script->name == L"a script.cmd" && equalsI(script->imagePath, dir + L"\\a script.cmd"));
        checkSwitching(what.c_str(), Source::StartupFolder, file, machine, kApprovedFolder);
        const std::wstring gone = dir + L"\\" + file;
        if (it && DeleteFileW(gone.c_str()))
            CHECK(!setStartupEnabled(*it, false).empty() && !binary(place(machine, kApprovedFolder), file));
    }

    // One as the shell itself writes it.
    const std::wstring dir = startupFolder(false), program = windowsDir() + L"\\System32\\cmd.exe";
    startupFolder(true);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HRESULT made = E_FAIL;
    {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> persist;
        made = CoCreateInstance(__uuidof(ShellLink), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
        if (SUCCEEDED(made)) made = link->SetPath(program.c_str());
        if (SUCCEEDED(made)) made = link->SetArguments(L"/c rem nothing");
        if (SUCCEEDED(made)) made = link.As(&persist);
        if (SUCCEEDED(made)) made = persist->Save((dir + L"\\by the shell.lnk").c_str(), TRUE);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (FAILED(made)) return skip(L"a shortcut made by the shell", format(L"the shell makes none (0x%08lX)", made));
    const auto items = enumStartupItems();
    const StartupItem* it = find(items, Source::StartupFolder, L"by the shell.lnk");
    expect(it && equalsI(it->imagePath, program) && equalsI(it->command, program + L" /c rem nothing"),
           L"a shortcut made by the shell is understood", it ? it->command : L"it is not listed");
}

// Shortcut files that anybody can put into his own Startup folder, for whoever lists it to read.
void testDamagedShortcuts() {
    clearRegistry();
    const std::wstring dir = startupFolder(false), target = L"C:\\Folder\\program.exe", arguments = L"/one /two";
    startupFolder(true);
    const Bytes good = shortcut(target, arguments);
    std::vector<std::pair<std::wstring, Bytes>> files;
    const auto with32 = [&](const wchar_t* what, size_t at, u32 v) {
        Bytes b = good;
        memcpy(&b[at], &v, sizeof(v));
        files.emplace_back(what, b);
    };
    with32(L"every flag set", kLinkFlags, 0xFFFFFFFF);
    with32(L"no flag set", kLinkFlags, 0);
    with32(L"an item list that is not there", kLinkFlags, 0x2 | 0x80 | 0x20 | 0x1);
    with32(L"another header size", 0, 0xFFFFFFFF);
    with32(L"a location of 4 GB", kLinkInfo, 0xFFFFFFFF);
    with32(L"a location of nothing", kLinkInfo, 0);
    with32(L"a location of three bytes", kLinkInfo, 3);
    with32(L"a path beyond the location", kLinkInfo + 28, 0xFFFFFFF0);
    with32(L"a path at its last byte", kLinkInfo + 28, static_cast<u32>(good.size() - kLinkInfo - 1));
    with32(L"a path in its header", kLinkInfo + 28, 1);
    with32(L"a path on the network that is nowhere", kLinkInfo + 8, 2);
    {
        Bytes b = good;
        const size_t count = b.size() - 4 - arguments.size() * 2 - 2;
        b[count] = b[count + 1] = 0xFF;
        files.emplace_back(L"arguments of 128 KB", b);
        files.emplace_back(L"2 MB of zeros behind it", good);
        files.back().second.resize(2 << 20, 0);
        files.emplace_back(L"empty", Bytes());
    }
    for (size_t n = 1; n < good.size(); ++n)
        files.emplace_back(format(L"cut after %zu bytes", n),
                           Bytes(good.begin(), good.begin() + static_cast<ptrdiff_t>(n)));
    Random random(10);
    for (int i = 0; i < 400; ++i) {
        Bytes b = good;
        for (u32 n = 1 + random.below(5); n > 0; --n)
            b[random.below(static_cast<u32>(b.size()))] = random.byte();
        files.emplace_back(format(L"damage %d", i), b);
    }
    for (const auto& [what, bytes] : files)
        writeFile(dir + L"\\" + what + L".lnk", bytes);

    const auto items = enumStartupItems();
    size_t missing = 0, wrong = 0;
    std::wstring first;
    for (const auto& [what, bytes] : files) {
        const StartupItem* it = find(items, Source::StartupFolder, what + L".lnk");
        missing += !it;
        if (!it) continue;
        // Either the shortcut itself stands in for what it starts, or something that was in the file does.
        const bool itself = equalsI(it->imagePath, dir + L"\\" + what + L".lnk");
        const bool fromFile = !it->imagePath.empty() && it->command.size() <= bytes.size() + 8;
        if (itself || fromFile) continue;
        if (!wrong++) first = what + L": " + it->command;
    }
    expect(items.size() == files.size() && missing == 0, L"a damaged shortcut is still listed",
           format(L"%zu of %zu are missing", missing, files.size()));
    expect(wrong == 0, L"and says nothing that is not in the file", first);
    const StartupItem* cut = find(items, Source::StartupFolder, L"cut after 80 bytes.lnk");
    CHECK(cut && equalsI(cut->imagePath, dir + L"\\cut after 80 bytes.lnk"));
}

// ---------------------------------------------------------------- the parts that need no computer
// A made-up computer that writes down what it is asked.
struct MadeUp {
    std::vector<std::wstring> files, asked;
    startupparse::ProgramLookup lookup() {
        startupparse::ProgramLookup l;
        l.expand = [](const std::wstring& s) {
            return s;
        };
        l.exists = [this](const std::wstring& path) {
            asked.push_back(path);
            return std::any_of(files.begin(), files.end(), [&](const std::wstring& f) { return equalsI(f, path); });
        };
        l.appPath = [this](const std::wstring& name) {
            asked.push_back(L"registered: " + name);
            return equalsI(name, L"known.exe") ? std::wstring(L"D:\\Known\\known.exe") : std::wstring();
        };
        l.searchDirs = {L"C:\\Windows\\System32", L"C:\\Windows"};
        return l;
    }
};

void testParsing() {
    using namespace startupparse;
    MadeUp pc;
    const auto program = [&](const std::wstring& command) {
        pc.asked.clear();
        return resolveProgram(command, pc.lookup());
    };
    // The order is the one CreateProcess goes by: the shortest path that is there wins.
    pc.files = {L"C:\\Program Files\\app one\\run.exe", L"C:\\Windows\\cmd.exe", L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Windows\\notepad.exe"};
    CHECK(program(L"C:\\Program Files\\app one\\run.exe /x") == pc.files[0] && pc.asked.size() == 5 &&
          pc.asked[0] == L"C:\\Program" && pc.asked[1] == L"C:\\Program.exe");
    CHECK(program(L"C:\\Program Files\\app one\\run /x") == pc.files[0]);
    pc.files.push_back(L"C:\\Program.exe");
    CHECK(program(L"C:\\Program Files\\app one\\run.exe /x") == L"C:\\Program.exe" &&
          program(L"\"C:\\Program Files\\app one\\run.exe\" /x") == pc.files[0]);
    CHECK(program(L"cmd /c x") == pc.files[2] && program(L"notepad.exe") == pc.files[3] &&
          program(L"known") == L"D:\\Known\\known.exe" && program(L"unknown").empty());
    CHECK(program(L"").empty() && program(L"   ").empty() && program(L"\"\"").empty() && pc.asked.empty());
    // A computer elsewhere can take long to answer, or never do: it is named, and not asked.
    for (const wchar_t* away :
         {L"\\\\server\\share\\tool.exe /x", L"\"\\\\server\\share\\tool.exe\" /x", L"//server/share/tool.exe"}) {
        const std::wstring named = program(away);
        expect(named.ends_with(L"tool.exe") && pc.asked.empty(), std::wstring(L"not looked at: ") + away, named);
    }
    // One look at the disk for every blank, up to a limit.
    std::wstring path = L"C:\\a", name = L"a";
    for (int i = 0; i < 40; ++i) {
        path += L" b";
        name += L" b";
    }
    (void)program(path);
    CHECK(pc.asked.size() > 20 && pc.asked.size() <= 64);
    (void)program(name);
    CHECK(!pc.asked.empty() && pc.asked.size() <= 12);
    CHECK((programCandidates(L"C:\\a b\\c.exe | x y") == std::vector<std::wstring>{L"C:\\a", L"C:\\a b\\c.exe"}) &&
          programCandidates(L"/switch").empty() && programCandidates(L"..\\x.exe").empty());
    CHECK((programCandidates(L"\"C:\\never closed") == std::vector<std::wstring>{L"C:\\never closed"}) &&
          unquote(L"  \"a b\" ") == L"a b" && unquote(L"\"") == L"\"");

    CHECK(runsOtherCode(L"cmd.exe") && runsOtherCode(L"RunDll32.EXE") && !runsOtherCode(L"cmd") &&
          !runsOtherCode(L"notepad.exe") && !runsOtherCode(L"") && !runsOtherCode(L"xcmd.exe"));
    CHECK(isClassId(L"{01234567-89ab-CDEF-0123-456789abcdef}") && !isClassId(L"01234567-89ab-CDEF-0123-456789abcdef") &&
          !isClassId(L"{01234567-89ab-CDEF-0123-456789abcdeg}") &&
          !isClassId(L"{01234567089ab-CDEF-0123-456789abcdef}") && !isClassId(L""));

    const ApprovedValue on = approvedValue(true, 99), off = approvedValue(false, 0x0102030405060708);
    CHECK(approvedSaysEnabled(REG_BINARY, on.data(), on.size()) &&
          !approvedSaysEnabled(REG_BINARY, off.data(), off.size()) && on[0] == 2 && off[0] == 3 && on[4] == 0 &&
          off[4] == 8 && off[11] == 1);
    const u8 odd = 7;
    CHECK(!approvedSaysEnabled(REG_BINARY, &odd, 1) && approvedSaysEnabled(REG_SZ, &odd, 1) &&
          approvedSaysEnabled(REG_BINARY, nullptr, 0));

    // Shortcut files as bytes.
    Shortcut link;
    const Bytes good = shortcut(L"C:\\a b\\x.exe", L"/one");
    CHECK(parseShortcut(good.data(), good.size(), link) && link.target == L"C:\\a b\\x.exe" &&
          link.arguments == L"/one");
    const Bytes plain = shortcut(L"C:\\x.exe", L"");
    CHECK(parseShortcut(plain.data(), plain.size(), link) && link.target == L"C:\\x.exe" && link.arguments.empty());
    CHECK(!parseShortcut(nullptr, 0, link) && link.target.empty());
    const Bytes variable = shortcutWithVariables(L"%SystemRoot%\\x.exe", L"/one");
    CHECK(parseShortcut(variable.data(), variable.size(), link) && link.target == L"%SystemRoot%\\x.exe" &&
          link.arguments == L"/one");
    // that block is cut off: there is no target
    CHECK(parseShortcut(variable.data(), variable.size() - 200, link) && link.target.empty());
    // Every length and thousands of kinds of damage: each buffer has exactly its size, so that an address
    // checker sees a read beyond it, and no more comes out than went in (a target is made of two texts).
    Random random(12);
    size_t wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        const Bytes& from = i % 2 ? good : variable;
        const size_t size = random.below(static_cast<u32>(from.size()) + 1);
        const std::unique_ptr<u8[]> bytes(new u8[size]);
        std::copy_n(from.begin(), size, bytes.get());
        for (u32 n = random.below(4); n && size; --n)
            bytes[random.below(static_cast<u32>(size))] = random.byte();
        parseShortcut(bytes.get(), size, link);
        wrong += link.target.size() > 2 * size || link.arguments.size() > size;
    }
    CHECK(wrong == 0);
}

// ---------------------------------------------------------------- threads, time, leaks
std::wstring textOf(const std::vector<StartupItem>& items) {
    std::vector<std::wstring> lines;
    for (const StartupItem& i : items)
        lines.push_back(
            i.location + L"|" + i.name + L"|" + i.command + L"|" + i.imagePath + L"|" + i.valueName +
            format(L"|%d%d%d%d%d", static_cast<int>(i.source), i.enabled, i.canToggle, i.allUsers, i.wow64));
    std::sort(lines.begin(), lines.end());
    std::wstring all;
    for (const std::wstring& l : lines)
        all += l + L"\n";
    return all;
}
void fillSandbox() {
    clearRegistry();
    for (int i = 0; i < 5; ++i)
        putText(place(i % 2 != 0, kRun), std::wstring(kPrefix) + std::to_wstring(i), L"cmd.exe /c rem");
    startupFolder(true);
    writeFile(startupFolder(false) + L"\\" + kPrefix + L"shortcut.lnk", shortcut(L"C:\\No Such Dir\\x.exe", L""));
}

// COM is needed for scheduled tasks: it has to work, and be left as it was, on a thread that has none
// and on one that lives in an apartment.
void testThreads() {
    fillSandbox();
    std::wstring bare, sta;
    bool untouched = false, still = false;
    std::thread([&] {
        bare = textOf(enumStartupItems());
        APTTYPE type;
        APTTYPEQUALIFIER qualifier;
        untouched = CoGetApartmentType(&type, &qualifier) == CO_E_NOTINITIALIZED;
    }).join();
    std::thread([&] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        sta = textOf(enumStartupItems());
        APTTYPE type = APTTYPE_CURRENT;
        APTTYPEQUALIFIER qualifier;
        still = SUCCEEDED(hr) && SUCCEEDED(CoGetApartmentType(&type, &qualifier)) &&
                (type == APTTYPE_STA || type == APTTYPE_MAINSTA);
        if (SUCCEEDED(hr)) CoUninitialize();
    }).join();
    CHECK(untouched && still);
    CHECK(split(bare, L'\n').size() == 6 && bare == sta);
    // Four at once, each on a thread of its own.
    std::atomic<int> different{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < 5; ++i)
                different += textOf(enumStartupItems()) != bare;
        });
    for (auto& t : threads)
        t.join();
    CHECK(different == 0);
}

void testLeaks() {
    fillSandbox();
    size_t wrong = 0;
    checkNoHandleLeft(L"listing the entries", 200, [&] { wrong += enumStartupItems().size() != 6; });
    CHECK(wrong == 0);
}

void testFirmwareTime() {
    DWORD wanted = 0, size = sizeof(wanted);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power", L"FwPOSTTime",
                     RRF_RT_REG_DWORD, nullptr, &wanted, &size) != ERROR_SUCCESS)
        wanted = 0;
    expect(lastBiosTimeMs() == wanted, L"the time the firmware took is what Windows noted",
           format(L"%u ms, wanted %lu", lastBiosTimeMs(), wanted));
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"startup_test",
                    {{L"isolation", L"in the sandbox, nothing of the real computer is seen", testIsolation},
                     {L"run", L"the Run keys, switched off and on", testRunKeys},
                     {L"unswitchable", L"RunOnce, policies, packaged apps", testUnswitchable},
                     {L"commands", L"which program a command line names", testCommands},
                     {L"folders", L"the Startup folders, switched off and on", testFolders},
                     {L"shortcuts", L"shortcut files that are damaged or lie", testDamagedShortcuts},
                     {L"parsing", L"command lines and shortcuts, on a made-up computer", testParsing},
                     {L"threads", L"with and without COM, several at once", testThreads},
                     {L"leaks", L"listing many times", testLeaks},
                     {L"firmware", L"the time the firmware took", testFirmwareTime}});
}
