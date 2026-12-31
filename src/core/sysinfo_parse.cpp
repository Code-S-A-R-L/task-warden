#include "core/sysinfo_parse.h"

namespace tw {

namespace {

// ---------------------------------------------------------------- SMBIOS
// The block starts with a header of its own (calling method, version, revision; the length of the
// table in its last four bytes), then the structures follow: type, length, handle, then the fields.
constexpr size_t kTableHeader = 8;
constexpr size_t kTableLengthAt = 4;
constexpr size_t kStructHeader = 4;
constexpr u8 kMemoryDevice = 17;   // structure type
// Fields of a memory device, as offsets into its structure. A structure is as long as the
// firmware's version of the standard made it.
constexpr size_t kSizeAt = 0x0C;              // word: megabytes, or kilobytes with the top bit set
constexpr size_t kFormFactorAt = 0x0E;        // byte
constexpr size_t kMemoryTypeAt = 0x12;        // byte
constexpr size_t kSpeedAt = 0x15;             // word: MT/s
constexpr size_t kExtendedSizeAt = 0x1C;      // dword: megabytes, when the word says 0x7FFF
constexpr size_t kConfiguredSpeedAt = 0x20;   // word: what the module actually runs at (2.7 and later)
constexpr size_t kTechnologyAt = 0x28;        // byte (3.2 and later)

template <class T>
T field(const u8* structure, size_t at) {
    T v;
    memcpy(&v, structure + at, sizeof(v));   // fields lie at odd addresses
    return v;
}

// Structures of this type also describe flash and ROM chips and storage-only modules: not a place for
// memory.
bool isWorkingMemory(const u8* s, size_t len) {
    const u8 type = s[kMemoryTypeAt];
    if (type >= 0x09 && type <= 0x0D) return false;   // ROM, flash, EEPROM, FEPROM, EPROM
    if (len <= kTechnologyAt) return true;
    const u8 technology = s[kTechnologyAt];
    return technology != 0x05 && technology != 0x07;   // NVDIMM-F and persistent memory modules
}

const wchar_t* memoryTypeName(u8 type) {
    switch (type) {
        case 0x12: return L"DDR";
        case 0x13: return L"DDR2";
        case 0x18: return L"DDR3";
        case 0x1A: return L"DDR4";
        case 0x1B: return L"LPDDR";
        case 0x1C: return L"LPDDR2";
        case 0x1D: return L"LPDDR3";
        case 0x1E: return L"LPDDR4";
        case 0x22: return L"DDR5";
        case 0x23: return L"LPDDR5";
        default: return L"";
    }
}

const wchar_t* formFactorName(u8 form) {
    static const wchar_t* const names[] = {L"",     L"Other",  L"Unknown",     L"SIMM",    L"SIP",  L"Chip",
                                           L"DIP",  L"ZIP",    L"Proprietary", L"DIMM",    L"TSOP", L"Row of chips",
                                           L"RIMM", L"SODIMM", L"SRIMM",       L"FB-DIMM", L"Die"};
    return form < std::size(names) ? names[form] : L"";
}

void readMemoryDevice(const u8* s, size_t len, SystemInfo& out) {
    if (len < kSpeedAt || !isWorkingMemory(s, len)) return;
    ++out.memorySlotsTotal;
    const u16 size = field<u16>(s, kSizeAt);
    u64 bytes = 0;
    if (size == 0 || size == 0xFFFF) return;   // empty, or not known
    if (size == 0x7FFF && len >= kExtendedSizeAt + 4)
        bytes = u64(field<u32>(s, kExtendedSizeAt) & 0x7FFFFFFF) << 20;
    else if (size & 0x8000)
        bytes = u64(size & 0x7FFF) << 10;
    else
        bytes = u64(size) << 20;
    if (!bytes) return;
    ++out.memorySlotsUsed;
    out.installedMemory += bytes;
    if (out.memoryFormFactor.empty()) out.memoryFormFactor = formFactorName(s[kFormFactorAt]);
    if (out.memoryType.empty()) out.memoryType = memoryTypeName(s[kMemoryTypeAt]);
    if (len < kSpeedAt + 2) return;
    u16 speed = field<u16>(s, kSpeedAt);
    if (len >= kConfiguredSpeedAt + 2) {
        const u16 configured = field<u16>(s, kConfiguredSpeedAt);
        if (configured && configured != 0xFFFF) speed = configured;
    }
    if (speed && speed != 0xFFFF) out.memorySpeedMHz = std::max<u32>(out.memorySpeedMHz, speed);
}

// ---------------------------------------------------------------- counter instance names
// The decimal number behind `key`. False when the key is not there, no digit follows, or the number is too large.
bool numberAfter(std::wstring_view name, std::wstring_view key, u32& out) {
    const size_t at = name.find(key);
    if (at == std::wstring_view::npos) return false;
    u64 value = 0;
    size_t i = at + key.size();
    const size_t first = i;
    for (; i < name.size() && name[i] >= L'0' && name[i] <= L'9'; ++i) {
        value = value * 10 + (u64)(name[i] - L'0');
        if (value > 0xFFFFFFFFull) return false;
    }
    if (i == first) return false;
    out = (u32)value;
    return true;
}

}   // namespace

std::wstring deviceText(std::wstring_view text) {
    std::wstring out(text);
    for (wchar_t& c : out)
        if (c < 0x20 || (c >= 0x7F && c < 0xA0)) c = L' ';
    return trim(out);
}

std::wstring descriptorText(const u8* block, size_t size, size_t offset) {
    if (!offset || offset >= size) return {};
    const char* text = reinterpret_cast<const char*>(block) + offset;
    return deviceText(widenAnsi(std::string_view(text, strnlen(text, size - offset))));
}

void parseSmbiosMemory(const u8* table, size_t size, SystemInfo& out) {
    if (size < kTableHeader) return;
    const u8* p = table + kTableHeader;
    const u8* const end = p + std::min<size_t>(field<u32>(table, kTableLengthAt), size - kTableHeader);
    while ((size_t)(end - p) >= kStructHeader) {
        const u8 type = p[0];
        const size_t len = p[1];
        if (len < kStructHeader || len > (size_t)(end - p)) break;
        if (type == kMemoryDevice) readMemoryDevice(p, len, out);
        // Skip the formatted area, then the string set (terminated by a double NUL).
        p += len;
        while (end - p >= 2 && (p[0] != 0 || p[1] != 0))
            ++p;
        if (end - p < 2) break;
        p += 2;
    }
}

bool parseGpuInstance(std::wstring_view name, GpuInstance& out) {
    out = {};
    if (!numberAfter(name, L"pid_", out.pid) || name.find(L"luid_0x") == std::wstring_view::npos) return false;
    u32 engine = 0;
    if (numberAfter(name, L"_eng_", engine) && engine <= 0xFFFF) out.engine = (int)engine;
    return true;
}

}   // namespace tw
