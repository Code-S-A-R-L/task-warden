// Tests for core/machine and core/hardening: the registry helpers and their sandbox, and the few
// functions the program relies on when it writes where an unprivileged user could have laid a trap.
// Everything happens in a temporary folder and a registry sandbox of the program's own.
#include "harness.h"

#include "core/hardening.h"

#include <set>

using namespace tests;

namespace {

// ---------------------------------------------------------------- registry
void testRegistryHelpers() {
    Sandbox::get();
    const RegPath key = reg::userKey(L"machine_test\\deeper");
    CHECK(!reg::keyExists(key));
    // what is not there is as good as deleted
    CHECK(reg::deleteKey(key) == ERROR_SUCCESS && reg::deleteValue(key, L"text") == ERROR_SUCCESS);
    std::wstring text;
    DWORD number = 0;
    CHECK(!reg::readString(key, L"text", text) && !reg::readDword(key, L"number", number));

    const std::wstring longText(5000, L'x');
    // the key is made on the way
    CHECK(reg::writeString(key, L"text", L"some \u00E9 text") == ERROR_SUCCESS && reg::keyExists(key));
    CHECK(reg::readString(key, L"text", text) && text == L"some \u00E9 text");
    CHECK(reg::writeString(key, L"text", longText) == ERROR_SUCCESS && reg::readString(key, L"text", text) &&
          text == longText);
    CHECK(reg::writeString(key, L"text", L"") == ERROR_SUCCESS && reg::readString(key, L"text", text) && text.empty());
    CHECK(reg::writeDword(key, L"number", 0xFFFFFFFE) == ERROR_SUCCESS && reg::readDword(key, L"number", number) &&
          number == 0xFFFFFFFE);
    CHECK(!reg::readDword(key, L"text", number) && !reg::readString(key, L"number", text));   // the other type

    // The two that have no reader here, read back directly.
    const u8 bytes[] = {1, 2, 3, 0, 255};
    CHECK(reg::writeBinary(key, L"bytes", bytes, sizeof(bytes)) == ERROR_SUCCESS &&
          reg::writeQword(key, L"large", 0x1122334455667788ull) == ERROR_SUCCESS);
    BYTE buf[16];
    DWORD type = 0, size = sizeof(buf);
    CHECK(RegGetValueW(key.root, key.path.c_str(), L"bytes", RRF_RT_ANY, &type, buf, &size) == ERROR_SUCCESS &&
          type == REG_BINARY && size == sizeof(bytes) && !memcmp(buf, bytes, size));
    size = sizeof(buf);
    CHECK(RegGetValueW(key.root, key.path.c_str(), L"large", RRF_RT_ANY, &type, buf, &size) == ERROR_SUCCESS &&
          type == REG_QWORD && size == 8 && *reinterpret_cast<const u64*>(buf) == 0x1122334455667788ull);

    CHECK(reg::deleteValue(key, L"text") == ERROR_SUCCESS && !reg::readString(key, L"text", text) &&
          reg::readDword(key, L"number", number));
    // it has a key below it: refused, and nothing is gone
    CHECK(reg::deleteKey(reg::userKey(L"machine_test")) != ERROR_SUCCESS && reg::keyExists(key));
    CHECK(reg::deleteKey(key) == ERROR_SUCCESS && !reg::keyExists(key));
}

// What gives another program its place back when this one leaves it: values as they are, and keys
// only when nothing of anybody's is left in them.
void testCopiedAndEmptied() {
    Sandbox::get();
    const RegPath from = reg::userKey(L"copy_test\\from"), to = reg::userKey(L"copy_test\\to"),
                  above = reg::userKey(L"copy_test");
    // (RegGetValue would mend a text without an end)
    const auto raw = [](const RegPath& k, const wchar_t* name, DWORD& type) {
        std::vector<BYTE> data(300000);
        DWORD size = static_cast<DWORD>(data.size());
        const reg::OpenKey open = reg::openKey(k, KEY_QUERY_VALUE);
        const bool ok = open && RegQueryValueExW(open.get(), name, nullptr, &type, data.data(), &size) == ERROR_SUCCESS;
        data.resize(ok ? size : 0);
        return ok ? data : std::vector<BYTE>{0xEE};   // (0xEE: there is none)
    };
    const std::vector<BYTE> odd{'a', 0, 'b', 0, 'c'}, large(200000, 0x5A), nothing;
    const struct {
        const wchar_t* name;
        DWORD type;
        const std::vector<BYTE>& data;
    } values[] = {{L"odd text", REG_SZ, odd},    {L"list", REG_MULTI_SZ, odd},  {L"with variables", REG_EXPAND_SZ, odd},
                  {L"large", REG_BINARY, large}, {L"empty", REG_NONE, nothing}, {L"strange", 0x4711, odd}};
    for (const auto& v : values) {
        if (RegSetKeyValueW(from.root, from.path.c_str(), v.name, v.type, v.data.data(),
                            static_cast<DWORD>(v.data.size())) != ERROR_SUCCESS)
            abandon(L"cannot write into the sandbox");
        // (What the registry holds is what counts: Windows itself ends a text that was written without an end.)
        DWORD type = 0xFFFF, typeThere = 0xFFFF;
        const std::vector<BYTE> there = raw(from, v.name, typeThere);
        const LONG rc = reg::copyValue(from, v.name, to, L"copy");
        const std::vector<BYTE> copied = raw(to, L"copy", type);
        expect(rc == ERROR_SUCCESS && copied == there && type == v.type && typeThere == v.type,
               std::wstring(L"copied with its type, byte for byte: ") + v.name,
               format(L"error %ld, type %lu, %zu bytes of %zu (%zu were written)", rc, type, copied.size(),
                      there.size(), v.data.size()));
    }
    DWORD type = 0;
    // what was there stays
    CHECK(reg::copyValue(from, L"missing", to, L"copy") == ERROR_FILE_NOT_FOUND && raw(to, L"copy", type) == odd);
    CHECK(reg::copyValue(reg::userKey(L"copy_test\\nowhere"), L"x", to, L"copy") != ERROR_SUCCESS &&
          raw(to, L"copy", type) == odd);

    CHECK(reg::deleteKeyIfEmpty(reg::userKey(L"copy_test\\nowhere")) == ERROR_SUCCESS);
    CHECK(reg::deleteKeyIfEmpty(to) == ERROR_SUCCESS && reg::keyExists(to));         // it has a value
    CHECK(reg::deleteKeyIfEmpty(above) == ERROR_SUCCESS && reg::keyExists(above));   // it has keys below it
    CHECK(reg::deleteValue(to, L"copy") == ERROR_SUCCESS && reg::deleteKeyIfEmpty(to) == ERROR_SUCCESS &&
          !reg::keyExists(to));
    CHECK(reg::deleteKey(from) == ERROR_SUCCESS && reg::deleteKeyIfEmpty(above) == ERROR_SUCCESS &&
          !reg::keyExists(above));

    // Filled in from this program's environment, or left to whoever reads it.
    const RegPath key = reg::userKey(L"written_test");
    std::wstring text;
    CHECK(RegSetKeyValueW(key.root, key.path.c_str(), L"path", REG_EXPAND_SZ, L"%SystemRoot%\\x", 30) == ERROR_SUCCESS);
    CHECK(reg::readStringAsWritten(key, L"path", text) && text == L"%SystemRoot%\\x" &&
          reg::readString(key, L"path", text) && equalsI(text, windowsDir() + L"\\x"));
    CHECK(reg::deleteKey(key) == ERROR_SUCCESS);
}

// The sandbox is what the tests of the installer and of the auto-start entries stand on.
void testSandbox() {
    const Sandbox& sandbox = Sandbox::get();
    const RegPath user = reg::userKey(L"Software\\Probe"), machine = reg::machineKey(L"Software\\Probe");
    CHECK(hooks::sandboxed() && hooks::sandboxFolder() == sandbox.folder());
    CHECK(user.root == HKEY_CURRENT_USER && machine.root == HKEY_CURRENT_USER);
    CHECK(user.path != machine.path && user.path.ends_with(L"\\Software\\Probe") &&
          machine.path.ends_with(L"\\Software\\Probe"));
    CHECK(reg::writeDword(machine, L"probe", 1) == ERROR_SUCCESS && !reg::keyExists(user));   // the two do not mix
    // And the real places have not seen it.
    HKEY real = nullptr;
    CHECK(RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Probe", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &real) !=
          ERROR_SUCCESS);
    if (real) RegCloseKey(real);
    CHECK(reg::deleteKey(machine) == ERROR_SUCCESS);
}

// The places of this computer itself, which the sandbox puts others in front of. They are only named here:
// nothing in them is read or changed.
void testRealPlaces() {
    class ThisComputer final : public Machine {};
    const ThisComputer real;
    const RegPath machine = real.machineKey(L"Software\\Probe"), user = real.userKey(L"Software\\Probe");
    CHECK(machine.root == HKEY_LOCAL_MACHINE && machine.path == L"Software\\Probe" && machine.view == KEY_WOW64_64KEY);
    CHECK(user.root == HKEY_CURRENT_USER && user.path == L"Software\\Probe");
    CHECK(real.guiProgram() == std::wstring_view(L"taskwarden.exe") &&
          real.cliProgram() == std::wstring_view(L"tw.exe"));
    // (What this test's environment says is right, as long as nobody has changed it: enough to compare with.)
    const auto variable = [](const wchar_t* name) {
        wchar_t text[MAX_PATH] = L"";
        const DWORD n = GetEnvironmentVariableW(name, text, _countof(text));
        return n && n < _countof(text) ? std::wstring(text) : std::wstring();
    };
    const std::wstring programs = variable(L"ProgramW6432"), data = variable(L"ProgramData");
    expect(equalsI(real.programFiles(), programs), L"programs are installed where Windows has them",
           real.programFiles() + L", " + programs);
    expect(equalsI(real.sharedData(), data), L"what copies with rights keep is with what is shared",
           real.sharedData() + L", " + data);
    expect(startsWithI(real.startMenu(), data + L"\\"), L"the Start menu is everybody's", real.startMenu());
    CHECK(real.refusal().empty() && real.rightsRefusal().empty() && real.mayChange() == isElevated());
    CHECK(real.historiesApart() && !real.ownUserOnly() && !real.startupFolder(true) && real.taskFolder() == L"\\" &&
          !real.bootSessions());
}

// ---------------------------------------------------------------- hardening
std::string contentOf(const std::wstring& path) {
    const std::vector<u8> bytes = readFile(path);
    return std::string(bytes.begin(), bytes.end());
}

void testOwnFiles() {
    const TempFolder folder(L"files");
    const std::wstring fresh = folder.file(L"fresh.txt"), precious = folder.file(L"precious.txt"),
                       second = folder.file(L"second name.txt"), link = folder.file(L"link.txt");
    const auto open = [](const std::wstring& path, DWORD disposition) {
        return Handle(openOwnFileForWrite(path, GENERIC_WRITE, FILE_SHARE_READ, disposition));
    };

    {
        const Handle f = open(fresh, CREATE_ALWAYS);
        DWORD written = 0;
        CHECK(f && WriteFile(f.get(), "one", 3, &written, nullptr) && written == 3);
    }
    CHECK(contentOf(fresh) == "one");
    {
        const Handle f = open(fresh, OPEN_ALWAYS);
        DWORD written = 0;
        CHECK(f && SetFilePointer(f.get(), 0, nullptr, FILE_END) == 3 &&
              WriteFile(f.get(), " two", 4, &written, nullptr));
    }
    CHECK(contentOf(fresh) == "one two");
    // nothing there; a folder
    CHECK(!open(folder.file(L"not there.txt"), OPEN_EXISTING) && !open(folder.path(), OPEN_EXISTING));
    // One that must not be there yet.
    const std::wstring made = folder.file(L"made.txt");
    CHECK(static_cast<bool>(open(made, CREATE_NEW)));
    SetLastError(ERROR_SUCCESS);
    const bool twice = static_cast<bool>(open(made, CREATE_NEW));
    const DWORD why = GetLastError();
    expect(!twice && why == ERROR_FILE_EXISTS, L"a new file is not made in the place of one that is there",
           format(L"error %lu", why));

    // A second name of a file that lies somewhere else: refused, and that file is left as it was.
    writeFile(precious, "do not touch");
    if (CreateHardLinkW(second.c_str(), precious.c_str(), nullptr)) {
        for (const DWORD disposition : {DWORD(OPEN_EXISTING), DWORD(OPEN_ALWAYS), DWORD(CREATE_ALWAYS)}) {
            const bool opened = static_cast<bool>(open(second, disposition));
            expect(!opened, format(L"a second name of another file is refused (disposition %lu)", disposition));
        }
        expect(contentOf(precious) == "do not touch", L"and the other file keeps its content");
    } else {
        skip(L"a file with a second name", errorMessage(GetLastError()));
    }
    // A link to it, where this user may make one.
    if (CreateSymbolicLinkW(link.c_str(), precious.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        for (const DWORD disposition : {DWORD(OPEN_EXISTING), DWORD(OPEN_ALWAYS), DWORD(CREATE_ALWAYS)}) {
            const bool opened = static_cast<bool>(open(link, disposition));
            expect(!opened || contentOf(precious) == "do not touch",
                   format(L"a link is not followed (disposition %lu)", disposition));
        }
        expect(contentOf(precious) == "do not touch", L"and what it leads to keeps its content");
    } else {
        skip(L"a link to another file", L"this user may not make links (" + errorMessage(GetLastError()) + L")");
    }
}

void testNamesAndRights() {
    std::set<std::wstring> seen;
    int malformed = 0;
    for (int i = 0; i < 2000; ++i) {
        const std::wstring name = randomName();
        malformed += name.size() != 32 || name.find_first_not_of(L"0123456789abcdef") != std::wstring::npos;
        seen.insert(name);
    }
    CHECK(malformed == 0 && seen.size() == 2000);

    // An object that only this user, the administrators and the system can open.
    ObjectSecurity security;
    CHECK(security.get() != nullptr);
    if (security.get()) {
        const std::wstring name = std::wstring(L"Local\\") + kPrefix + randomName();
        const Handle made(CreateEventW(security.get(), TRUE, FALSE, name.c_str()));
        CHECK(static_cast<bool>(made));
        const Handle again(OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name.c_str()));   // this user can
        CHECK(static_cast<bool>(again));
        PACL dacl = nullptr;
        BOOL present = FALSE, defaulted = FALSE;
        CHECK(GetSecurityDescriptorDacl(security.get()->lpSecurityDescriptor, &present, &dacl, &defaulted) && present &&
              dacl);
        bool everyone = false;
        BYTE world[SECURITY_MAX_SID_SIZE];
        DWORD worldSize = sizeof(world);
        if (dacl && CreateWellKnownSid(WinWorldSid, nullptr, world, &worldSize)) {
            for (WORD i = 0; i < dacl->AceCount; ++i) {
                void* ace = nullptr;
                if (GetAce(dacl, i, &ace))
                    everyone |= EqualSid(&static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart, world) != 0;
            }
        }
        CHECK(dacl && dacl->AceCount > 0 && !everyone);   // an empty list, or none, would mean something else entirely
    }

    // One for administrators only: this user's own programs cannot open it without those rights, not
    // even to change who may, which the owner of an object otherwise always can.
    ObjectSecurity closed(Admit::Administrators);
    if (!CHECK(closed.valid() && closed.get())) return;
    const std::wstring name = std::wstring(L"Local\\") + kPrefix + randomName();
    const Handle made(CreateEventW(closed.get(), TRUE, FALSE, name.c_str()));
    CHECK(static_cast<bool>(made));
    for (const DWORD access : {DWORD(SYNCHRONIZE), DWORD(EVENT_MODIFY_STATE), DWORD(READ_CONTROL), DWORD(WRITE_DAC)}) {
        const Handle again(OpenEventW(access, FALSE, name.c_str()));
        const DWORD why = again ? ERROR_SUCCESS : GetLastError();
        if (isElevated())
            expect(static_cast<bool>(again), format(L"an administrator may open it (access 0x%lX)", access),
                   errorMessage(why));
        else
            expect(!again && why == ERROR_ACCESS_DENIED,
                   format(L"without administrator rights it cannot be opened (access 0x%lX)", access),
                   errorMessage(why));
    }
}

// The pipe through which an elevated copy reports: only a name that this program can have made is taken
// from a command line.
void testPipeNames() {
    const std::wstring digits = L"0123456789abcdef0123456789abcdef";
    // (Its beginning is not repeated here: whatever it is, it is what the header promises.)
    const std::wstring stem = L"TaskWarden-report-", whole = stem + digits;
    // with or without the place where pipes are
    const std::wstring front = validPipeName(whole) ? L"" : L"\\\\.\\pipe\\";
    if (!expect(validPipeName(front + whole), L"a name as this program makes it", front + whole)) return;
    const std::wstring good = front + whole;
    const auto refused = [&](const wchar_t* what, const std::wstring& name) {
        expect(!validPipeName(name), std::wstring(L"refused: ") + what, name);
    };
    refused(L"nothing", L"");
    refused(L"the beginning alone", front + stem);
    refused(L"31 digits", good.substr(0, good.size() - 1));
    refused(L"33 digits", good + L"0");
    refused(L"capitals", front + stem + L"0123456789ABCDEF0123456789abcdef");
    refused(L"a letter that is no digit", front + stem + L"0123456789abcdeg0123456789abcdef");
    refused(L"a digit of another script", front + stem + L"\u0661" + digits.substr(1));
    refused(L"another beginning", front + L"TaskWarden-reporT-" + digits);
    refused(L"something in front", L"x" + good);
    refused(L"a path in it", front + stem + L"..\\..\\6789abcdef0123456789abcdef");
    refused(L"another computer", L"\\\\server\\pipe\\" + whole);
    refused(L"a zero inside", front + stem + digits.substr(0, 10) + std::wstring(1, L'\0') + digits.substr(11));
    refused(L"a zero at the end", good + std::wstring(1, L'\0'));
    refused(L"a line break at the end", good + L"\n");
}

// What the program asks of Windows for its own protection holds for the rest of a process's life: a copy of
// this test asks for it. The exit code says what was not as it should be.
int hardenedCopy() {
    if (hardeningState().asked) return 10;
    hardenProcess();
    constexpr u32 kAll = kHeapEndsOnCorruption | kDllsFromSystem32Only | kSafeSearchPath | kNoRemoteDlls |
                         kNoExtensionPoints | kSystemFontsOnly;
    HardeningState s = hardeningState();
    if (s.asked != kAll) return 11;
    if (s.inForce & ~s.asked) return 12;
    // on every Windows this runs on
    constexpr u32 kEverywhere = kDllsFromSystem32Only | kNoRemoteDlls | kNoExtensionPoints;
    if ((s.inForce & kEverywhere) != kEverywhere) return 13;
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    if (!GetProcessMitigationPolicy(GetCurrentProcess(), ProcessImageLoadPolicy, &images, sizeof(images)) ||
        !images.NoRemoteImages || !images.NoLowMandatoryLabelImages)
        return 14;
    hardenForRights();
    s = hardeningState();
    if (((s.asked & kNoForeignJunctions) != 0) != isElevated()) return 15;
    const std::wstring text = hardeningText();
    if (s.inForce == s.asked ? !text.starts_with(L"all ") : text.starts_with(L"all ")) return 16;
    return kExitPassed;
}
void testHardening() {
    Child copy;
    copy.start(exePath(), L"harden");
    const bool ended = copy.waitForEnd(60000);
    expect(ended && copy.exitCode() == kExitPassed, L"a process can be hardened, and says what is in force",
           format(L"exit code %lu", copy.exitCode()));
}

void testSpreadsheetCells() {
    CHECK(spreadsheetSafe(L"plain") == L"plain" && spreadsheetSafe(L"").empty() && spreadsheetSafe(L"a=b") == L"a=b");
    for (const wchar_t* formula : {L"=1+1", L"+1", L"-1", L"@SUM(A1)", L"\t=1", L"\r=1"})
        expect(spreadsheetSafe(formula) == std::wstring(L"'") + formula,
               L"a cell that a spreadsheet would calculate is made text", formula);
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && !wcscmp(argv[1], L"harden")) return hardenedCopy();
    return runCases(
        argc, argv, L"machine_test",
        {{L"sandbox", L"the registry sandbox the tests stand on", testSandbox},
         {L"real-places", L"what is installed and registered where, without it", testRealPlaces},
         {L"registry", L"writing, reading and deleting registry values", testRegistryHelpers},
         {L"registry-copies", L"values copied as they are, keys removed only when empty", testCopiedAndEmptied},
         {L"pipe-names", L"which name of a pipe is taken from a command line", testPipeNames},
         {L"own-files", L"files opened for writing are never somebody else's", testOwnFiles},
         {L"names", L"names nobody can guess, objects nobody else can open", testNamesAndRights},
         {L"hardening", L"what the program asks of Windows for its own protection", testHardening},
         {L"cells", L"text for a spreadsheet", testSpreadsheetCells}});
}
