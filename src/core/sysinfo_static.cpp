// The facts about this computer that do not change while it runs.
#include "core/sysinfo.h"

#if defined(_M_X64) || defined(_M_IX86)
#include <intrin.h>
#endif

#include "core/nt.h"
#include "core/sysinfo_parse.h"

namespace tw {

namespace {

void readMemoryModules(SystemInfo& si) {
    const DWORD size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (!size) return;
    std::vector<u8> table(size);
    const DWORD got = GetSystemFirmwareTable('RSMB', 0, table.data(), size);
    if (!got || got > size) return;
    parseSmbiosMemory(table.data(), got, si);
}

void readCpuTopology(SystemInfo& si) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    if (!len) return;
    std::vector<BYTE> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationAll,
                                          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len))
        return;
    u32 sockets = 0, cores = 0;
    std::vector<BYTE> classes;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        switch (e->Relationship) {
            case RelationProcessorCore:
                ++cores;
                classes.push_back(e->Processor.EfficiencyClass);
                break;
            case RelationProcessorPackage: ++sockets; break;
            case RelationCache:
                if (e->Cache.Level == 1)
                    si.l1Cache += e->Cache.CacheSize;
                else if (e->Cache.Level == 2)
                    si.l2Cache += e->Cache.CacheSize;
                else if (e->Cache.Level == 3)
                    si.l3Cache += e->Cache.CacheSize;
                break;
            default: break;
        }
        if (!e->Size) break;
        off += e->Size;
    }
    si.sockets = std::max<u32>(1, sockets);
    si.cores = cores;
    if (!classes.empty()) {
        BYTE hi = *std::max_element(classes.begin(), classes.end());
        BYTE lo = *std::min_element(classes.begin(), classes.end());
        if (hi != lo) {
            for (BYTE c : classes)
                (c == hi ? si.performanceCores : si.efficiencyCores)++;
        }
    }
}

// Is there a hypervisor under us, and is it our own? On a computer with Hyper-V or core isolation,
// Windows itself runs on one, as the partition that may create others: the "root". Any other Windows
// that sees a hypervisor is a guest. (A guest that runs a hypervisor of its own looks like a root; it
// is one, one level further up.)
void readVirtualization(SystemInfo& si) {
    bool root = false;
#if defined(_M_X64) || defined(_M_IX86)
    int regs[4] = {};
    __cpuid(regs, 1);
    si.hypervisorPresent = ((u32)regs[2] >> 31) != 0;
    if (si.hypervisorPresent) {
        __cpuid(regs, 0x40000000);   // highest leaf of the hypervisor, and its name
        const bool microsoft = memcmp(&regs[1], "Microsoft Hv", 12) == 0 && (u32)regs[0] >= 0x40000003;
        if (microsoft) {
            __cpuid(regs, 0x40000003);   // what this partition may do
            root = (regs[1] & 1) != 0;   // create partitions
        }
    }
#endif
    si.virtualMachine = si.hypervisorPresent && !root;
    // Under a running hypervisor of its own, Windows no longer sees the firmware switch as on.
    si.virtualizationEnabled = IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) || root;
}

// When the kernel started. Setting the clock moves this along with it, so that up time stays right.
u64 readBootTime() {
    constexpr auto kSystemTimeOfDayInformation = static_cast<nt::SysInfoClass>(3);
    struct TimeOfDay {   // SYSTEM_TIMEOFDAY_INFORMATION
        LARGE_INTEGER bootTime, currentTime, timeZoneBias;
        ULONG timeZoneId, reserved;
        ULONGLONG bootTimeBias, sleepTimeBias;
    } tod{};
    static_assert(sizeof(TimeOfDay) == 48);
    if (nt::ok(nt::NtQuerySystemInformation(kSystemTimeOfDayInformation, &tod, sizeof(tod), nullptr)) &&
        tod.bootTime.QuadPart > 0)
        return (u64)tod.bootTime.QuadPart;
    return nowFileTime() - GetTickCount64() * 10000ULL;
}

}   // namespace

std::shared_ptr<const SystemInfo> readSystemInfo() {
    auto si = std::make_shared<SystemInfo>();

    wchar_t name[256];
    DWORD n = _countof(name);
    if (GetComputerNameExW(ComputerNameDnsHostname, name, &n)) si->machineName.assign(name, n);

    const wchar_t* cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring product, display, build;
    DWORD ubr = 0, major = 10, minor = 0;
    regReadString(HKEY_LOCAL_MACHINE, cv, L"ProductName", product);
    regReadString(HKEY_LOCAL_MACHINE, cv, L"DisplayVersion", display);
    regReadString(HKEY_LOCAL_MACHINE, cv, L"CurrentBuildNumber", build);
    regReadDword(HKEY_LOCAL_MACHINE, cv, L"UBR", ubr);
    regReadDword(HKEY_LOCAL_MACHINE, cv, L"CurrentMajorVersionNumber", major);
    regReadDword(HKEY_LOCAL_MACHINE, cv, L"CurrentMinorVersionNumber", minor);
    int buildNum = _wtoi(build.c_str());
    // The registry still says "Windows 10" on Windows 11.
    if (buildNum >= 22000) {
        size_t p = product.find(L"Windows 10");
        if (p != std::wstring::npos) product.replace(p, 10, L"Windows 11");
    }
    si->osName = product;
    si->osVersion = format(L"%lu.%lu.%s.%lu", major, minor, build.c_str(), ubr);
    if (!display.empty()) si->osVersion += L" (" + display + L")";
    si->bootTime = readBootTime();

    const wchar_t* cpuKey = L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    regReadString(HKEY_LOCAL_MACHINE, cpuKey, L"ProcessorNameString", si->cpuName);
    si->cpuName = trim(si->cpuName);
    DWORD mhz = 0;
    if (regReadDword(HKEY_LOCAL_MACHINE, cpuKey, L"~MHz", mhz)) si->baseMHz = mhz;
    si->logical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    readCpuTopology(*si);
    if (!si->cores) si->cores = si->logical;
    readVirtualization(*si);
    readMemoryModules(*si);
    return si;
}

}   // namespace tw
