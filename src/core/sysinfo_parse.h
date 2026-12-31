// Taking apart what comes from outside Windows: firmware tables, device descriptors, names made up by
// drivers. All of it can be damaged or malicious, so every length and offset in it is checked against
// the size of the block it came in. Pure functions: no system call, nothing remembered.
#pragma once

#include "core/sysinfo.h"

namespace tw {

// Text from a device or a radio, made fit to show: control characters become blanks, the ends are trimmed.
std::wstring deviceText(std::wstring_view text);
// The NUL-terminated string at `offset` in a descriptor of `size` bytes, as deviceText. Empty when the
// offset is 0 ("not given") or lies outside.
std::wstring descriptorText(const u8* block, size_t size, size_t offset);

// Memory slots, sizes, type and speed from the SMBIOS table, as GetSystemFirmwareTable('RSMB') returns it.
// Adds to the memory fields of `out`; stops at the first structure that does not fit.
void parseSmbiosMemory(const u8* table, size_t size, SystemInfo& out);

// The instance name of a GPU performance counter: "pid_1234_luid_0x00000000_0x0000D3A5_phys_0_eng_3_engtype_3D".
struct GpuInstance {
    u32 pid = 0;
    int engine = -1;   // -1 for the memory counters, which are not per engine
};
bool parseGpuInstance(std::wstring_view name, GpuInstance& out);

}   // namespace tw
