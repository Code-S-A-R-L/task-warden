// Files and structures put together byte by byte, the way the program or format that makes them does:
// what the tests damage, and what the fuzz targets (tests/fuzz) begin with. Nothing here uses the code
// under test.
#pragma once

#include "core/common.h"

#include <array>
#include <initializer_list>

namespace samples {

using namespace tw;
using Bytes = std::vector<u8>;

// ---------------------------------------------------------------- bytes
inline void put(Bytes& b, const void* data, size_t n) {
    b.insert(b.end(), static_cast<const u8*>(data), static_cast<const u8*>(data) + n);
}
inline void put16(Bytes& b, u32 v) {
    b.push_back(static_cast<u8>(v));
    b.push_back(static_cast<u8>(v >> 8));
}
inline void put32(Bytes& b, u32 v) {
    put16(b, v);
    put16(b, v >> 16);
}
inline void putWide(Bytes& b, std::wstring_view text, bool end = true) {
    for (const wchar_t c : text)
        put16(b, c);
    if (end) put16(b, 0);
}
inline Bytes bytesOf(std::string_view text) {
    return Bytes(text.begin(), text.end());
}

// ---------------------------------------------------------------- PNG files
inline void be32(Bytes& out, u32 v) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<u8>(v >> shift));
}
inline u32 readBe32(const u8* p) {
    return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
}

inline u32 crcOf(const u8* p, size_t n) {
    u32 crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}
inline u32 adlerOf(const Bytes& data) {
    u32 a = 1, b = 0;
    for (const u8 v : data) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

inline void addChunk(Bytes& out, const char (&type)[5], const Bytes& body) {
    be32(out, static_cast<u32>(body.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
    be32(out, crcOf(out.data() + start, out.size() - start));
}

inline constexpr u8 kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

// A zlib stream that stores the data as it is.
inline Bytes stored(const Bytes& data) {
    Bytes z{0x78, 0x01};
    size_t at = 0;
    do {
        const size_t n = std::min<size_t>(data.size() - at, 65535);
        z.push_back(at + n == data.size() ? 1 : 0);
        z.push_back(static_cast<u8>(n));
        z.push_back(static_cast<u8>(n >> 8));
        z.push_back(static_cast<u8>(~n));
        z.push_back(static_cast<u8>(~n >> 8));
        z.insert(z.end(), data.begin() + static_cast<ptrdiff_t>(at), data.begin() + static_cast<ptrdiff_t>(at + n));
        at += n;
    } while (at < data.size());
    be32(z, adlerOf(data));
    return z;
}

struct Header {
    u32 w = 1, h = 1;
    u8 depth = 8, colour = 2, compression = 0, filter = 0, interlace = 0;
};
enum : u8 { kGrey = 0, kRgb = 2, kPalette = 3, kGreyAlpha = 4, kRgba = 6 };

inline Bytes headerBody(const Header& h) {
    Bytes b;
    be32(b, h.w);
    be32(b, h.h);
    for (const u8 v : {h.depth, h.colour, h.compression, h.filter, h.interlace})
        b.push_back(v);
    return b;
}

// `zlib` holds the scanlines, each with its filter byte in front.
inline Bytes image(const Header& h, const Bytes& zlib, const Bytes& palette = {}, const Bytes& transparency = {}) {
    Bytes png(kSignature, kSignature + 8);
    addChunk(png, "IHDR", headerBody(h));
    if (!palette.empty()) addChunk(png, "PLTE", palette);
    if (!transparency.empty()) addChunk(png, "tRNS", transparency);
    addChunk(png, "IDAT", zlib);
    addChunk(png, "IEND", {});
    return png;
}

// ---------------------------------------------------------------- version resources
struct VersionSpec {
    std::array<u16, 4> file{1, 2, 3, 4}, product{5, 6, 7, 8};
    const wchar_t* table = L"040904B0";
    std::optional<u32> translation = 0x04B00409;   // what \VarFileInfo names; none: there is no such block
    std::vector<std::pair<const wchar_t*, std::wstring>> strings;
};

// The block as the resource compiler makes it: {length, value length, type, key, padding, value,
// padding, children}, each block inside the one above.
class VersionWriter {
public:
    Bytes bytes;
    size_t open(const wchar_t* key, size_t valueLength, bool text) {
        pad();
        const size_t at = bytes.size();
        put16(bytes, 0);
        put16(bytes, static_cast<u32>(valueLength));
        put16(bytes, text ? 1 : 0);
        putWide(bytes, key);
        pad();
        return at;
    }
    void close(size_t at) {
        const u16 length = static_cast<u16>(bytes.size() - at);
        memcpy(&bytes[at], &length, 2);
    }
    void pad() {
        while (bytes.size() % 4)
            bytes.push_back(0);
    }
};

inline Bytes versionBlock(const VersionSpec& spec) {
    VersionWriter w;
    VS_FIXEDFILEINFO fixed{};
    fixed.dwSignature = VS_FFI_SIGNATURE;
    fixed.dwStrucVersion = VS_FFI_STRUCVERSION;
    fixed.dwFileVersionMS = static_cast<DWORD>(MAKELONG(spec.file[1], spec.file[0]));
    fixed.dwFileVersionLS = static_cast<DWORD>(MAKELONG(spec.file[3], spec.file[2]));
    fixed.dwProductVersionMS = static_cast<DWORD>(MAKELONG(spec.product[1], spec.product[0]));
    fixed.dwProductVersionLS = static_cast<DWORD>(MAKELONG(spec.product[3], spec.product[2]));
    fixed.dwFileOS = VOS_NT_WINDOWS32;
    fixed.dwFileType = VFT_APP;
    const size_t root = w.open(L"VS_VERSION_INFO", sizeof(fixed), false);
    put(w.bytes, &fixed, sizeof(fixed));
    if (!spec.strings.empty()) {
        const size_t info = w.open(L"StringFileInfo", 0, true);
        const size_t table = w.open(spec.table, 0, true);
        for (const auto& [name, value] : spec.strings) {
            const size_t entry = w.open(name, value.size() + 1, true);
            putWide(w.bytes, value);
            w.close(entry);
        }
        w.close(table);
        w.close(info);
    }
    if (spec.translation) {
        const size_t info = w.open(L"VarFileInfo", 0, true);
        const size_t entry = w.open(L"Translation", 4, false);
        put32(w.bytes, *spec.translation);
        w.close(entry);
        w.close(info);
    }
    w.close(root);
    return w.bytes;
}

inline const std::vector<std::pair<const wchar_t*, std::wstring>> kStrings = {{L"CompanyName", L"Example S\u00E0rl"},
                                                                              {L"FileDescription", L"A file for tests"},
                                                                              {L"FileVersion", L"9.9 (not this one)"},
                                                                              {L"LegalCopyright", L"\u00A9 nobody"},
                                                                              {L"OriginalFilename", L"example.exe"},
                                                                              {L"ProductName", L"Examples"},
                                                                              {L"ProductVersion", L"8.8"}};

// ---------------------------------------------------------------- icons
struct Pixel {
    u8 b = 0, g = 0, r = 0, a = 0;   // not premultiplied
};
using Picture = std::function<Pixel(int x, int y)>;

// One picture of an icon: header, rows from the bottom up, and the mask of what is transparent.
inline Bytes iconFrame(int size, const Picture& picture) {
    Bytes b;
    BITMAPINFOHEADER h{};
    h.biSize = sizeof(h);
    h.biWidth = size;
    h.biHeight = size * 2;
    h.biPlanes = 1;
    h.biBitCount = 32;
    put(b, &h, sizeof(h));
    for (int y = size - 1; y >= 0; --y)
        for (int x = 0; x < size; ++x) {
            const Pixel p = picture(x, y);
            for (const u8 v : {p.b, p.g, p.r, p.a})
                b.push_back(v);
        }
    const int stride = (size + 31) / 32 * 4;
    for (int y = size - 1; y >= 0; --y) {
        std::vector<u8> row(static_cast<size_t>(stride), 0);
        for (int x = 0; x < size; ++x)
            if (!picture(x, y).a) row[static_cast<size_t>(x / 8)] |= static_cast<u8>(0x80 >> (x % 8));
        put(b, row.data(), row.size());
    }
    return b;
}
// The same with a palette: every pixel is the number of a colour, all of them opaque.
inline Bytes paletteFrame(int size, u16 depth) {
    Bytes b;
    BITMAPINFOHEADER h{};
    h.biSize = sizeof(h);
    h.biWidth = size;
    h.biHeight = size * 2;
    h.biPlanes = 1;
    h.biBitCount = depth;
    put(b, &h, sizeof(h));
    for (u32 i = 0; i < (1u << depth); ++i)
        put32(b, i * 0x00010203u & 0xFFFFFFu);
    const size_t rows = static_cast<size_t>(size), stride = (rows * depth + 31) / 32 * 4, mask = (rows + 31) / 32 * 4;
    for (size_t i = 0; i < stride * rows; ++i)
        b.push_back(static_cast<u8>(i * 37));
    b.resize(b.size() + mask * rows, 0);
    return b;
}

struct Frame {
    int size;
    Bytes data;
};
inline Bytes iconDirectory(const std::vector<Frame>& frames, bool file) {   // of a .ico file, or of the resource
    Bytes b;
    put16(b, 0);
    put16(b, 1);
    put16(b, static_cast<u32>(frames.size()));
    u32 offset = 6 + 16 * static_cast<u32>(frames.size());
    for (size_t i = 0; i < frames.size(); ++i) {
        b.push_back(static_cast<u8>(frames[i].size));
        b.push_back(static_cast<u8>(frames[i].size));
        b.push_back(0);
        b.push_back(0);
        put16(b, 1);
        put16(b, 32);
        put32(b, static_cast<u32>(frames[i].data.size()));
        if (file)
            put32(b, offset);
        else
            put16(b, static_cast<u32>(i + 1));
        offset += static_cast<u32>(frames[i].data.size());
    }
    if (file)
        for (const Frame& f : frames)
            put(b, f.data.data(), f.data.size());
    return b;
}

// ---------------------------------------------------------------- the kernel's trace events
// S-1-5-21-1-2-3-1001
inline constexpr u8 kSid[] = {1, 5, 0, 0, 0, 0, 0, 5, 21, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0xE9, 3, 0, 0};

// The event of a process as the kernel writes it. `version` 4 added a word of flags in front of the account.
inline Bytes processEvent(u8 version, bool withSid, const char* image, const wchar_t* commandLine) {
    Bytes b(8, 0);          // address of the process object
    put32(b, 4242);         // process id
    put32(b, 17);           // its parent
    put32(b, 1);            // session
    put32(b, 0xC0000005);   // exit status
    b.resize(32, 0);        // page table address
    if (version >= 4) put32(b, 0);
    if (withSid) {
        put32(b, 0x1000);   // a pointer (any value but zero), padding, attributes, padding
        b.resize(b.size() + 12, 0);
        put(b, kSid, sizeof(kSid));
    } else {
        put32(b, 0);
    }
    put(b, image, strlen(image) + 1);
    putWide(b, commandLine);
    return b;
}

// A payload field by field, as it lies in memory: a value and the bytes it takes.
struct Field {
    u64 value;
    size_t bytes;
};
inline Bytes layout(std::initializer_list<Field> fields) {
    Bytes b;
    for (const Field& f : fields)
        put(b, &f.value, f.bytes);
    return b;
}

// ---------------------------------------------------------------- shortcuts
inline constexpr size_t kLinkFlags = 0x14, kLinkInfo = 0x4C;   // where things are in a shortcut made here

// A shortcut file with a target on a disk, and arguments (see the format's description, MS-SHLLINK).
inline Bytes shortcut(const std::wstring& target, const std::wstring& arguments) {
    Bytes b;
    put32(b, 0x4C);
    for (const int v : {0x01, 0x14, 0x02, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46})
        b.push_back(static_cast<u8>(v));
    put32(b, 0x2 | 0x80 | (arguments.empty() ? 0 : 0x20));   // it has a LinkInfo and Unicode texts, and maybe arguments
    b.resize(kLinkInfo, 0);
    const u32 header = 0x24, volume = 17, ansi = header + volume, wide = ansi + 2,
              length = wide + static_cast<u32>(target.size() + 1) * 2 + 2;
    for (const u32 v : {length, header, u32(1), header, ansi, u32(0), ansi + 1, wide, length - 2})
        put32(b, v);
    // the disk: fixed, a serial number, no label
    for (const u32 v : {volume, u32(3), u32(0x1234), u32(16)})
        put32(b, v);
    b.push_back(0);
    put16(b, 0);   // target and rest in the old alphabet: none
    putWide(b, target);
    put16(b, 0);
    if (!arguments.empty()) {
        put16(b, static_cast<u32>(arguments.size()));
        putWide(b, arguments, false);
    }
    put32(b, 0);
    return b;
}
// The same with a target that has %variables%: that one stands in a block of its own at the end, and
// the place noted beside it is not to be used.
inline Bytes shortcutWithVariables(const std::wstring& target, const std::wstring& arguments) {
    constexpr size_t kAnsi = 260, kWide = 520;   // bytes: the target twice, in rooms of a fixed size
    Bytes b = shortcut(L"C:\\not\\this.exe", arguments);
    b.resize(b.size() - 4);
    b[kLinkFlags + 1] |= 0x1;
    const size_t block = b.size();
    put32(b, static_cast<u32>(8 + kAnsi + kWide));
    put32(b, 0xA0000001);
    b.resize(block + 8 + kAnsi, 0);
    putWide(b, target);
    b.resize(block + 8 + kAnsi + kWide, 0);
    put32(b, 0);
    return b;
}

}   // namespace samples
