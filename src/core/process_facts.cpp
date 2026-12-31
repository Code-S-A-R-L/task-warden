#include "core/process_facts.h"

#include <iterator>

#include "core/nt.h"
#include "core/rescue_console_vital.h"

namespace tw::facts {

namespace {
// The longest path the kernel can hand out: the length of its strings is a 16-bit number of bytes.
constexpr DWORD kLongestPathChars = 32767;

Arch archFromMachine(USHORT machine) {
    switch (machine) {
        case IMAGE_FILE_MACHINE_I386: return Arch::X86;
        case IMAGE_FILE_MACHINE_AMD64: return Arch::X64;
        case IMAGE_FILE_MACHINE_ARMNT: return Arch::Arm;
        case IMAGE_FILE_MACHINE_ARM64: return Arch::Arm64;
        default: return Arch::Unknown;
    }
}

// The vital ones, which Windows all runs as SYSTEM, and two more whose owner is known.
constexpr auto kCorePrograms = [] {
    using P = CoreProgram;
    std::array<P, std::size(kVitalPrograms) + 2> all{};
    constexpr size_t kVital = std::size(kVitalPrograms);
    for (size_t n = 0; n < kVital; ++n) {
        const std::wstring_view name = kVitalPrograms[n];
        const bool single = std::any_of(std::begin(kVitalInSession0), std::end(kVitalInSession0),
                                        [&](const wchar_t* one) { return name == one; });
        all[n] = {name.data(), P::Owner::System, single ? P::Place::SessionZero : P::Place::EverySession,
                  name == kVitalUnmarked ? VitalFile::Unmarked : VitalFile::Marked};
    }
    all[kVital] = {L"dwm.exe", P::Owner::WindowManager, P::Place::EverySession, VitalFile::None};
    all[kVital + 1] = {L"fontdrvhost.exe", P::Owner::FontDriver, P::Place::EverySession, VitalFile::None};
    return all;
}();

// (It has had both spellings in releases of Windows.)
constexpr const wchar_t* kCompressionStores[] = {L"Memory Compression", L"MemCompression"};

// The folders under %SystemRoot% that hold Windows' own programs.
constexpr const wchar_t* kProgramFolders[] = {
    L"System32",
    L"SysWOW64",
    L"SysArm32",
    L"SystemApps",
    L"ImmersiveControlPanel",
    L"WinSxS",
    L"servicing",
    L"UUS",
    L"Microsoft.NET",
    L"PrintDialog",
    L"BrowserCore",
    L"IME",
    L"InputMethod",
    L"GameBarPresenceWriter",
};
// Folders inside those that a standard installation lets ordinary users write to.
constexpr const wchar_t* kUserWritable[] = {
    L"System32\\Tasks\\",
    L"System32\\Tasks_Migrated\\",
    L"System32\\spool\\PRINTERS\\",
    L"System32\\spool\\SERVERS\\",
    L"System32\\spool\\drivers\\color\\",
    L"System32\\Microsoft\\Crypto\\RSA\\MachineKeys\\",
    L"System32\\com\\dmp\\",
    L"System32\\FxsTmp\\",
    L"SysWOW64\\Tasks\\",
    L"SysWOW64\\com\\dmp\\",
    L"SysWOW64\\FxsTmp\\",
};
}   // namespace

bool imageNameById(u32 pid, std::wstring& ntName) {
    ntName.clear();
    nt::SystemProcessIdInfo info{};
    info.ProcessId = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(pid));
    wchar_t usual[1024];   // long enough for nearly every program
    info.ImageName.Buffer = usual;
    info.ImageName.MaximumLength = sizeof(usual);
    nt::NTSTATUS st = nt::NtQuerySystemInformation(nt::SystemProcessIdInformation, &info, sizeof(info), nullptr);
    std::vector<wchar_t> any;
    if (nt::bufferTooSmall(st)) {
        any.resize(kLongestPathChars);
        info.ImageName.Length = 0;
        info.ImageName.Buffer = any.data();
        info.ImageName.MaximumLength = static_cast<USHORT>(any.size() * sizeof(wchar_t));
        st = nt::NtQuerySystemInformation(nt::SystemProcessIdInformation, &info, sizeof(info), nullptr);
    }
    if (!nt::ok(st)) return false;
    ntName = info.ImageName.view();
    return !ntName.empty();
}

std::wstring commandLineOf(HANDLE process) {
    constexpr ULONG kLongest = sizeof(nt::UStr) + 0x10000;   // the string's length is a 16-bit number of bytes
    ULONG need = 0;
    nt::NtQueryInformationProcess(process, nt::ProcessCommandLineInformation, nullptr, 0, &need);
    if (need < sizeof(nt::UStr) || need > kLongest) return {};
    std::vector<u8> buf(need);
    if (!nt::ok(nt::NtQueryInformationProcess(process, nt::ProcessCommandLineInformation, buf.data(), need, &need)))
        return {};
    return std::wstring(reinterpret_cast<const nt::UStr*>(buf.data())->view());
}

std::wstring protectionOf(HANDLE process) {
    BYTE level = 0;   // PS_PROTECTION: the kind in the low three bits, who signed the program in the high four
    if (!nt::ok(
            nt::NtQueryInformationProcess(process, nt::ProcessProtectionInformation, &level, sizeof(level), nullptr)) ||
        !level)
        return {};
    static constexpr const wchar_t* kSigners[] = {L"None",    L"Authenticode", L"CodeGen",   L"Antimalware", L"Lsa",
                                                  L"Windows", L"WinTcb",       L"WinSystem", L"App"};
    const u32 bits = level, kind = bits & 7, signer = bits >> 4;
    return format(L"%s (%s)",
                  kind == 1   ? L"PPL"
                  : kind == 2 ? L"PP"
                              : L"Protected",
                  signer < _countof(kSigners) ? kSigners[signer] : L"?");
}

Arch architectureOf(HANDLE process, bool& wow64) {
    wow64 = false;
    USHORT machine = 0, native = 0;
    if (!IsWow64Process2(process, &machine, &native)) return Arch::Unknown;
    if (machine != IMAGE_FILE_MACHINE_UNKNOWN) {
        wow64 = true;
        return archFromMachine(machine);
    }
    // "Not WOW64" is not the same as "native": on Windows for ARM an x64 program is emulated
    // without it. Windows 11 says which machine a process really is; before that there were none.
    if (native == IMAGE_FILE_MACHINE_ARM64) {
        PROCESS_MACHINE_INFORMATION info{};
        if (GetProcessInformation(process, ProcessMachineTypeInfo, &info, sizeof(info)) &&
            info.ProcessMachine != IMAGE_FILE_MACHINE_UNKNOWN)
            return archFromMachine(info.ProcessMachine);
    }
    return archFromMachine(native);
}

u64 creationTime(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    return GetProcessTimes(process, &created, &exited, &kernel, &user) ? fileTimeToU64(created) : 0;
}

u64 creationTimeFromList(u32 pid) {
    std::vector<u8> buf;
    size_t valid = 0;
    if (!nt::ok(nt::querySystemInfo(nt::SystemProcessInformation, buf, &valid))) return 0;
    nt::ProcessWalk walk(buf.data(), valid, nt::SystemProcessInformation);
    while (const nt::SystemProcessInfo* p = walk.next())
        if (idOf(p->UniqueProcessId) == pid) return static_cast<u64>(p->CreateTime.QuadPart);
    return 0;
}

const CoreProgram* coreProgram(std::wstring_view dosPath) {
    const std::wstring folder = windowsDir() + L"\\System32\\";
    if (!startsWithI(dosPath, folder)) return nullptr;
    const std::wstring_view name = dosPath.substr(folder.size());
    for (const CoreProgram& p : kCorePrograms)
        if (equalsI(name, p.name)) return &p;
    return nullptr;
}

bool isCompressionStoreName(std::wstring_view name) {
    for (const wchar_t* store : kCompressionStores)
        if (name == store) return true;
    return false;
}

bool isKernelProcess(std::wstring_view name, u32 session, std::wstring_view ntName) {
    if (session != 0 || ntName.find(L'\\') != std::wstring_view::npos) return false;
    for (const wchar_t* one : kVitalKernelProcesses)
        if (name == one) return true;
    return false;
}

bool isInItsPlace(const CoreProgram& program, nt::ProcessWalk list, const nt::SystemProcessInfo& one,
                  std::wstring_view image) {
    if (program.place == CoreProgram::Place::SessionZero) return one.SessionId == 0;
    while (const nt::SystemProcessInfo* p = list.next())
        if (p->SessionId == one.SessionId && p->CreateTime.QuadPart < one.CreateTime.QuadPart &&
            equalsI(list.imageName(), image))
            return false;
    return !list.damaged();
}

VitalMark vitalMark(HANDLE process) {
    ULONG mark = 0;
    if (!process ||
        !nt::ok(nt::NtQueryInformationProcess(process, nt::ProcessBreakOnTermination, &mark, sizeof(mark), nullptr)))
        return VitalMark::MayNotAsk;
    return mark ? VitalMark::Marked : VitalMark::NotMarked;
}

RunsAs runsAs(const UserOfToken& user) {
    if (!user.get()) return RunsAs::NotKnown;
    return IsWellKnownSid(user.get(), WinLocalSystemSid) ? RunsAs::System : RunsAs::SomebodyElse;
}

bool isVital(u32 pid) {
    if (pid == kPidIdle || pid == kPidSystem) return true;
    // to the end: its number then stays its own
    const Handle hold(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    const VitalMark mark = vitalMark(hold.get());
    if (mark == VitalMark::Marked) return true;
    std::wstring name;
    if (!imageNameById(pid, name)) return false;
    const bool hasFile = name.find(L'\\') != std::wstring::npos;
    const CoreProgram* core = hasFile ? coreProgram(ntPathToDos(name)) : nullptr;
    if (hasFile && (!core || core->vital == VitalFile::None)) return false;

    // The rest hangs on where it runs and since when, which the kernel's list says of every process.
    std::vector<u8> buf;
    size_t valid = 0;
    // (no memory for it: what may be vital is left alone)
    if (!nt::ok(nt::querySystemInfo(nt::SystemProcessInformation, buf, &valid))) return true;
    const nt::ProcessWalk all(buf.data(), valid, nt::SystemProcessInformation);
    nt::ProcessWalk walk = all;
    while (const nt::SystemProcessInfo* p = walk.next()) {
        if (idOf(p->UniqueProcessId) != pid) continue;
        if (!hasFile) return isKernelProcess(name, p->SessionId, name);
        Handle token;
        const bool open = hold && OpenProcessToken(hold.get(), TOKEN_QUERY, token.put());
        const RunsAs user = open ? runsAs(UserOfToken(token.get())) : RunsAs::NotKnown;
        return isVitalProcess(mark, core->vital, user, isInItsPlace(*core, all, *p, walk.imageName()));
    }
    return false;
}

bool isWindowsFile(std::wstring_view dosPath) {
    const std::wstring root = windowsDir() + L"\\";
    if (!startsWithI(dosPath, root)) return false;
    const std::wstring_view rest = dosPath.substr(root.size());
    const size_t slash = rest.find(L'\\');
    if (slash == std::wstring_view::npos) return true;   // directly in the Windows folder (explorer.exe)
    for (const wchar_t* folder : kUserWritable)
        if (startsWithI(rest, folder)) return false;
    for (const wchar_t* folder : kProgramFolders)
        if (equalsI(rest.substr(0, slash), folder)) return true;
    return false;
}

}   // namespace tw::facts
