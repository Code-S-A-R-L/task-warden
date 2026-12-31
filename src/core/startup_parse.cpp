#include "core/startup_parse.h"

#include "core/install_command.h"

namespace tw::startupparse {

namespace {

constexpr wchar_t kBlanks[] = L" \t";
constexpr wchar_t kNeverInPaths[] = L"\"<>|*?";

bool isLetter(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}
bool isHexDigit(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f');
}

}   // namespace

// ================================================================ command lines
bool isDrivePath(std::wstring_view p) {
    return p.size() >= 3 && isLetter(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
}

bool isUncPath(std::wstring_view p) {
    return p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/');
}

std::wstring unquote(std::wstring_view text) {
    std::wstring s = trim(text);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') s = s.substr(1, s.size() - 2);
    return s;
}

std::vector<std::wstring> programCandidates(std::wstring_view commandLine) {
    // A path may have many blanks in it, and looking at one is quick. A bare name is looked for in
    // every search directory, and hardly ever has a blank.
    constexpr size_t kMostPaths = 32, kMostNames = 4;
    const std::wstring cmd = trim(commandLine);
    if (cmd.empty()) return {};
    if (cmd[0] == L'"') {
        const size_t close = cmd.find(L'"', 1);
        return {cmd.substr(1, close == std::wstring::npos ? std::wstring::npos : close - 1)};
    }
    const bool isPath = isDrivePath(cmd) || isUncPath(cmd);
    std::vector<std::wstring> out;
    for (size_t at = 0; out.size() < (isPath ? kMostPaths : kMostNames);) {
        const size_t blank = cmd.find_first_of(kBlanks, at);
        std::wstring candidate = cmd.substr(0, blank);
        if (candidate.find_first_of(kNeverInPaths) != std::wstring::npos) break;
        // relative to a folder nobody can know, or a switch
        if (!isPath && candidate.find_first_of(L"\\/:") != std::wstring::npos) break;
        out.push_back(std::move(candidate));
        if (blank == std::wstring::npos) break;
        at = cmd.find_first_not_of(kBlanks, blank);   // (there is something: `cmd` has no blanks at its end)
    }
    return out;
}

std::wstring findProgram(const std::wstring& candidate, const ProgramLookup& lookup) {
    if (candidate.empty() || isUncPath(candidate)) return {};
    const bool hasExtension = baseName(candidate).find(L'.') != std::wstring::npos;
    if (isDrivePath(candidate)) {
        if (lookup.exists(candidate)) return candidate;
        if (!hasExtension && lookup.exists(candidate + L".exe")) return candidate + L".exe";
        return {};
    }
    if (candidate.find_first_of(L"\\/:") != std::wstring::npos) return {};
    const std::wstring file = hasExtension ? candidate : candidate + L".exe";
    for (const std::wstring& dir : lookup.searchDirs) {
        std::wstring path = dir + L"\\" + file;
        if (lookup.exists(path)) return path;
    }
    return lookup.appPath(file);
}

std::wstring resolveProgram(const std::wstring& commandLine, const ProgramLookup& lookup) {
    const std::wstring cmd = trim(lookup.expand(commandLine));
    for (const std::wstring& candidate : programCandidates(cmd))
        if (std::wstring found = findProgram(candidate, lookup); !found.empty()) return found;

    // Nothing exists. A full path still tells what the entry was for.
    std::wstring named = splitCommand(cmd).program;
    return isDrivePath(named) || isUncPath(named) ? named : std::wstring();
}

bool runsOtherCode(std::wstring_view fileName) {
    static constexpr std::wstring_view kHosts[] = {L"bitsadmin.exe",
                                                   L"certutil.exe",
                                                   L"cmd.exe",
                                                   L"conhost.exe",
                                                   L"control.exe",
                                                   L"cscript.exe",
                                                   L"explorer.exe",
                                                   L"forfiles.exe",
                                                   L"hh.exe",
                                                   L"installutil.exe",
                                                   L"mmc.exe",
                                                   L"msbuild.exe",
                                                   L"mshta.exe",
                                                   L"msiexec.exe",
                                                   L"pcalua.exe",
                                                   L"powershell.exe",
                                                   L"powershell_ise.exe",
                                                   L"reg.exe",
                                                   L"regasm.exe",
                                                   L"regsvcs.exe",
                                                   L"regsvr32.exe",
                                                   L"rundll32.exe",
                                                   L"runscripthelper.exe",
                                                   L"schtasks.exe",
                                                   L"scriptrunner.exe",
                                                   L"svchost.exe",
                                                   L"wmic.exe",
                                                   L"wscript.exe",
                                                   L"wsl.exe",
                                                   L"bash.exe",
                                                   L"net.exe",
                                                   L"sc.exe"};
    return std::any_of(std::begin(kHosts), std::end(kHosts),
                       [&](std::wstring_view host) { return equalsI(fileName, host); });
}

bool isClassId(std::wstring_view s) {
    if (s.size() != 38 || s.front() != L'{' || s.back() != L'}') return false;
    for (size_t i = 1; i < 37; ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? s[i] != L'-' : !isHexDigit(s[i])) return false;
    }
    return true;
}

// ================================================================ StartupApproved values
bool approvedSaysEnabled(DWORD type, const u8* data, size_t size) {
    return type != REG_BINARY || size == 0 || (data[0] & 1) == 0;
}

ApprovedValue approvedValue(bool enabled, u64 now) {
    ApprovedValue v{};
    v[0] = enabled ? 0x02 : 0x03;
    if (!enabled) memcpy(v.data() + 4, &now, sizeof(now));
    return v;
}

// ================================================================ shortcut files
namespace {

// Little-endian numbers and text out of a block of bytes, never beyond its end.
class Reader {
public:
    Reader(const u8* data, size_t size) : data_(data), size_(size) {}
    size_t size() const { return size_; }
    bool holds(size_t at, size_t bytes) const { return at <= size_ && bytes <= size_ - at; }
    bool u16At(size_t at, u32& v) const {
        if (!holds(at, 2)) return false;
        v = data_[at] | u32(data_[at + 1]) << 8;
        return true;
    }
    bool u32At(size_t at, u32& v) const {
        if (!holds(at, 4)) return false;
        v = data_[at] | u32(data_[at + 1]) << 8 | u32(data_[at + 2]) << 16 | u32(data_[at + 3]) << 24;
        return true;
    }
    // Text from `at` up to its end mark, or to `end`.
    std::wstring wide(size_t at, size_t end) const {
        std::wstring s;
        end = std::min(end, size_);
        for (; at < end && end - at >= 2 && s.size() < kLongestText; at += 2) {
            const wchar_t c = wchar_t(data_[at] | data_[at + 1] << 8);
            if (!c) break;
            s.push_back(c);
        }
        return s;
    }
    std::wstring ansi(size_t at, size_t end) const {
        std::string s;
        end = std::min(end, size_);
        for (; at < end && data_[at] && s.size() < kLongestText; ++at)
            s.push_back(char(data_[at]));
        return widenAnsi(s);
    }

private:
    static constexpr size_t kLongestText = 32767;   // the longest command line there is
    const u8* data_;
    size_t size_;
};

constexpr size_t kLinkHeader = 0x4C;
enum LinkFlags : u32 {
    HasIdList = 0x1,
    HasLinkInfo = 0x2,
    HasName = 0x4,
    HasRelativePath = 0x8,
    HasWorkingDir = 0x10,
    HasArguments = 0x20,
    HasIconLocation = 0x40,
    IsUnicode = 0x80,
    ForceNoLinkInfo = 0x100,
};

// The LinkInfo block: where the target was when the shortcut was made. Its offsets count from its
// own beginning, `base`; `size` is what it claims to have, and is known to be there.
std::wstring targetOfLinkInfo(const Reader& r, size_t base, u32 size) {
    enum : u32 { LocalPath = 1, NetworkPath = 2 };
    const size_t end = base + size;
    u32 header = 0, flags = 0, path = 0, network = 0;
    u32 suffix = 0, pathWide = 0, suffixWide = 0;
    if (size < 28 || !r.u32At(base + 4, header) || !r.u32At(base + 8, flags) || !r.u32At(base + 16, path) ||
        !r.u32At(base + 20, network) || !r.u32At(base + 24, suffix))
        return {};
    if (header >= 0x24 && size >= 0x24) {   // a later form of the block has the texts in Unicode as well
        r.u32At(base + 28, pathWide);
        r.u32At(base + 32, suffixWide);
    }
    const auto text = [&](u32 ansi, u32 wide) {
        std::wstring s;
        if (wide && wide < size) s = r.wide(base + wide, end);
        if (s.empty() && ansi && ansi < size) s = r.ansi(base + ansi, end);
        return s;
    };
    if (flags & LocalPath) {
        const std::wstring local = text(path, pathWide);
        return local.empty() ? local : local + text(suffix, suffixWide);
    }
    if ((flags & NetworkPath) && network && network < size) {
        u32 name = 0, nameWide = 0;
        const size_t block = base + network;
        if (!r.u32At(block + 8, name)) return {};
        if (name > 0x14) r.u32At(block + 20, nameWide);
        std::wstring share;
        if (nameWide && nameWide < size - network) share = r.wide(block + nameWide, end);
        if (share.empty() && name && name < size - network) share = r.ansi(block + name, end);
        return share.empty() ? share : share + L"\\" + text(suffix, suffixWide);
    }
    return {};
}

// A target written with %variables% is kept in a block of its own behind everything else.
std::wstring targetWithVariables(const Reader& r, size_t at) {
    constexpr u32 kSignature = 0xA0000001;
    constexpr size_t kAnsi = 8, kWide = kAnsi + 260, kEnd = kWide + 520;
    u32 size = 0, signature = 0;
    while (r.u32At(at, size) && size >= 8 && r.holds(at, size) && r.u32At(at + 4, signature)) {
        if (signature == kSignature && size >= kEnd) {
            const std::wstring wide = r.wide(at + kWide, at + kEnd);
            return wide.empty() ? r.ansi(at + kAnsi, at + kWide) : wide;
        }
        at += size;
    }
    return {};
}

}   // namespace

bool parseShortcut(const u8* data, size_t size, Shortcut& out) {
    static const u8 kClass[16] = {0x01, 0x14, 0x02, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    out = {};
    const Reader r(data, size);
    u32 header = 0, flags = 0;
    if (!r.holds(0, kLinkHeader) || !r.u32At(0, header) || header != kLinkHeader ||
        memcmp(data + 4, kClass, sizeof(kClass)) != 0 || !r.u32At(0x14, flags))
        return false;

    size_t at = kLinkHeader;
    u32 length = 0;
    if (flags & HasIdList) {
        if (!r.u16At(at, length) || !r.holds(at + 2, length)) return false;
        at += 2 + size_t(length);
    }
    std::wstring target;
    if (flags & HasLinkInfo) {
        if (!r.u32At(at, length) || length < 4 || !r.holds(at, length)) return false;
        if (!(flags & ForceNoLinkInfo)) target = targetOfLinkInfo(r, at, length);
        at += length;
    }
    // Texts, each with its number of characters in front, in this order.
    std::wstring arguments;
    for (const u32 which : {HasName, HasRelativePath, HasWorkingDir, HasArguments, HasIconLocation}) {
        if (!(flags & which)) continue;
        if (!r.u16At(at, length)) return false;
        const size_t bytes = (flags & IsUnicode) ? size_t(length) * 2 : length;
        at += 2;
        if (!r.holds(at, bytes)) return false;
        if (which == HasArguments) arguments = (flags & IsUnicode) ? r.wide(at, at + bytes) : r.ansi(at, at + bytes);
        at += bytes;
    }
    if (target.empty()) target = targetWithVariables(r, at);
    out.target = std::move(target);
    out.arguments = std::move(arguments);
    return true;
}

}   // namespace tw::startupparse
