#include "core/png.h"

#include <cstdlib>
#include <cstring>

#include "core/fileinfo_files.h"

namespace tw {

namespace {

// ================================================================ the format
constexpr u8 kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
constexpr size_t kChunkFrame = 12;   // length, type and checksum around a chunk's body
constexpr size_t kHeaderBody = 13;
constexpr size_t kZlibHeader = 2, kZlibTrailer = 4;
enum Colour : u8 { kGrey = 0, kRgb = 2, kPalette = 3, kGreyAlpha = 4, kRgba = 6 };

// What this program is willing to read and write.
constexpr u32 kMaxEdge = 4096;
constexpr LONGLONG kMaxFileBytes = 8 * 1024 * 1024;
constexpr LONGLONG kMinFileBytes = sizeof(kSignature) + kChunkFrame + kHeaderBody;
constexpr size_t kInflateSlack = 64;          // some writers put a few bytes more than the rows into the data
constexpr u64 kMaxPixelsWritten = 1u << 28;   // far more than all screens of a machine together

u32 be32(const u8* p) {
    return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
}
u16 be16(const u8* p) {
    return u16(p[0] << 8 | p[1]);
}

void put32(std::vector<u8>& v, u32 x) {
    v.push_back(u8(x >> 24));
    v.push_back(u8(x >> 16));
    v.push_back(u8(x >> 8));
    v.push_back(u8(x));
}

// ================================================================ checksums
struct CrcTable {
    u32 v[256];
    CrcTable() {
        for (u32 i = 0; i < 256; ++i) {
            u32 c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            v[i] = c;
        }
    }
};

u32 crc32(const u8* p, size_t n) {
    static const CrcTable table;
    u32 crc = ~0u;
    for (size_t i = 0; i < n; ++i)
        crc = table.v[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

u32 adler32(const std::vector<u8>& data) {
    constexpr u32 kPrime = 65521;
    constexpr size_t kRun = 5552;   // so many bytes can be added up before the sums outgrow 32 bits
    u32 a = 1, b = 0;
    for (size_t i = 0; i < data.size();) {
        const size_t end = std::min(data.size(), i + kRun);
        for (; i < end; ++i) {
            a += data[i];
            b += a;
        }
        a %= kPrime;
        b %= kPrime;
    }
    return b << 16 | a;
}

// ================================================================ deflate, both ways (RFC 1951)
// Lengths and distances are sent as a code and a number of extra bits that are added to its base.
constexpr int kLengthCodes = 29, kDistanceCodes = 30;
constexpr u16 kLengthBase[kLengthCodes] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                           31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr u8 kLengthExtra[kLengthCodes] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                           2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr u16 kDistanceBase[kDistanceCodes] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                               33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                               1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr u8 kDistanceExtra[kDistanceCodes] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                               6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr int kEndOfBlock = 256, kFirstLength = 257;
constexpr int kMaxMatch = 258, kMinMatch = 3, kMaxDistance = 32768;

struct BitReader {
    const u8* p;
    size_t n, pos = 0;
    u32 buf = 0;
    int cnt = 0;        // bits in `buf`: always fewer than eight between calls
    bool err = false;   // read past the end

    u32 take(int need) {
        u32 val = buf;
        while (cnt < need) {
            if (pos >= n) {
                err = true;
                return 0;
            }
            val |= u32(p[pos++]) << cnt;
            cnt += 8;
        }
        buf = val >> need;
        cnt -= need;
        return val & ((1u << need) - 1);
    }
    void toByteBoundary() {
        buf = 0;
        cnt = 0;
    }
};

struct Huffman {
    u16 count[16] = {};
    u16 symbol[288] = {};
};

// Canonical Huffman table from code lengths. False when the lengths over-subscribe the code space.
bool buildHuffman(Huffman& h, const u16* length, int n) {
    for (auto& c : h.count)
        c = 0;
    for (int i = 0; i < n; ++i)
        ++h.count[length[i]];
    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return false;
    }
    u16 offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; ++len)
        offs[len + 1] = u16(offs[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (length[s]) h.symbol[offs[length[s]]++] = u16(s);
    return true;
}

// -1: no such code, or the data has ended.
int decodeSymbol(BitReader& s, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= int(s.take(1));
        if (s.err) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

bool inflateBlock(BitReader& s, std::vector<u8>& out, const Huffman& lit, const Huffman& dist, size_t limit) {
    for (;;) {
        const int sym = decodeSymbol(s, lit);
        if (sym < 0) return false;
        if (sym == kEndOfBlock) return true;
        if (sym < kEndOfBlock) {
            out.push_back(u8(sym));
        } else {
            const int lengthCode = sym - kFirstLength;
            if (lengthCode >= kLengthCodes) return false;
            const size_t len = kLengthBase[lengthCode] + s.take(kLengthExtra[lengthCode]);
            const int distanceCode = decodeSymbol(s, dist);
            if (distanceCode < 0 || distanceCode >= kDistanceCodes) return false;
            const size_t d = kDistanceBase[distanceCode] + s.take(kDistanceExtra[distanceCode]);
            if (s.err || d > out.size()) return false;
            const size_t from = out.size() - d;
            for (size_t i = 0; i < len; ++i)
                out.push_back(out[from + i]);   // (the copy may overlap what it writes)
        }
        if (out.size() > limit) return false;
    }
}

struct FixedCodes {
    Huffman lit, dist;
    FixedCodes() {
        u16 l[288];
        for (int i = 0; i < 144; ++i)
            l[i] = 8;
        for (int i = 144; i < 256; ++i)
            l[i] = 9;
        for (int i = 256; i < 280; ++i)
            l[i] = 7;
        for (int i = 280; i < 288; ++i)
            l[i] = 8;
        buildHuffman(lit, l, 288);
        for (int i = 0; i < kDistanceCodes; ++i)
            l[i] = 5;
        buildHuffman(dist, l, kDistanceCodes);
    }
};

// The code tables a block brings with it, themselves Huffman-coded.
bool readOwnCodes(BitReader& s, Huffman& lit, Huffman& dist) {
    static const u8 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int nlen = int(s.take(5)) + 257, ndist = int(s.take(5)) + 1, ncode = int(s.take(4)) + 4;
    if (s.err || nlen > 286 || ndist > kDistanceCodes) return false;
    u16 lengths[19] = {};
    for (int i = 0; i < ncode; ++i)
        lengths[order[i]] = u16(s.take(3));
    Huffman lencode;
    if (s.err || !buildHuffman(lencode, lengths, 19)) return false;
    u16 all[286 + kDistanceCodes] = {};
    for (int i = 0; i < nlen + ndist;) {
        const int sym = decodeSymbol(s, lencode);
        if (sym < 0) return false;
        if (sym < 16) {
            all[i++] = u16(sym);
            continue;
        }
        u16 value = 0;
        int repeat;
        if (sym == 16) {
            if (i == 0) return false;
            value = all[i - 1];
            repeat = 3 + int(s.take(2));
        } else if (sym == 17) {
            repeat = 3 + int(s.take(3));
        } else {
            repeat = 11 + int(s.take(7));
        }
        if (s.err || i + repeat > nlen + ndist) return false;
        while (repeat--)
            all[i++] = value;
    }
    return all[kEndOfBlock] != 0 && buildHuffman(lit, all, nlen) && buildHuffman(dist, all + nlen, ndist);
}

// Unpacks into `out`, never more than `limit` bytes (and a match). `used`: how much of the data it took.
bool inflate(const u8* data, size_t n, std::vector<u8>& out, size_t limit, size_t& used) {
    BitReader s{data, n};
    for (;;) {
        const u32 last = s.take(1), type = s.take(2);
        if (s.err) return false;
        if (type == 0) {   // stored as it is
            s.toByteBoundary();
            if (n - s.pos < 4) return false;
            const u32 len = data[s.pos] | u32(data[s.pos + 1]) << 8, complement = data[s.pos + 2] | u32(data[s.pos + 3])
                                                                                                        << 8;
            s.pos += 4;
            if ((len ^ 0xFFFF) != complement || len > n - s.pos || len > limit - out.size()) return false;
            out.insert(out.end(), data + s.pos, data + s.pos + len);
            s.pos += len;
        } else if (type == 1) {
            static const FixedCodes fixed;
            if (!inflateBlock(s, out, fixed.lit, fixed.dist, limit)) return false;
        } else if (type == 2) {
            Huffman lit, dist;
            if (!readOwnCodes(s, lit, dist) || !inflateBlock(s, out, lit, dist, limit)) return false;
        } else {
            return false;
        }
        if (last) break;
    }
    used = s.pos;   // (a started byte is a used one)
    return !s.err;
}

// Unpacks a zlib stream (RFC 1950): two bytes of header, the data, and a checksum of the result.
bool unzip(const std::vector<u8>& z, std::vector<u8>& out, size_t limit) {
    constexpr u8 kMethodDeflate = 8, kPresetDictionary = 0x20;
    if (z.size() < kZlibHeader + kZlibTrailer) return false;
    if ((z[0] & 0x0F) != kMethodDeflate || (u32(z[0]) << 8 | z[1]) % 31 != 0 || (z[1] & kPresetDictionary))
        return false;
    const u8* data = z.data() + kZlibHeader;
    const size_t n = z.size() - kZlibHeader;
    size_t used = 0;
    if (!inflate(data, n, out, limit, used) || n - used < kZlibTrailer) return false;
    return adler32(out) == be32(data + used);
}

// ================================================================ reading, stage by stage
// What the chunks of a file say, checked against the standard and the limits.
struct Contents {
    u32 w = 0, h = 0;
    int depth = 0;   // bits per sample
    u8 colour = 0;
    int channels = 0;          // samples per pixel
    u8 palette[256][4] = {};   // red, green, blue, alpha
    bool hasPalette = false;
    bool hasClearColour = false;   // one colour of a grey or RGB image that stands for "transparent"
    u16 clearColour[3] = {};
    std::vector<u8> zlib;

    size_t rowBytes() const { return (size_t(w) * channels * depth + 7) / 8; }
    // the distance the row filters look back
    size_t pixelBytes() const { return std::max<size_t>(1, size_t(channels) * depth / 8); }
};

// Samples per pixel, or 0 when the standard has no such combination.
int channelsOf(u8 colour, int depth) {
    const bool whole = depth == 8 || depth == 16, part = depth == 1 || depth == 2 || depth == 4;
    switch (colour) {
        case kGrey: return whole || part ? 1 : 0;
        case kPalette: return depth == 8 || part ? 1 : 0;
        case kRgb: return whole ? 3 : 0;
        case kGreyAlpha: return whole ? 2 : 0;
        case kRgba: return whole ? 4 : 0;
        default: return 0;
    }
}

bool readHeader(const u8* body, u32 length, const PngLimits& limits, Contents& c) {
    if (length != kHeaderBody) return false;
    c.w = be32(body);
    c.h = be32(body + 4);
    c.depth = body[8];
    c.colour = body[9];
    c.channels = channelsOf(c.colour, c.depth);
    const u8 compression = body[10], filter = body[11], interlace = body[12];
    if (compression != 0 || filter != 0) return false;   // the standard knows only one of each
    if (interlace != 0) return false;                    // valid, but not supported
    return c.channels && c.w && c.h && c.w <= kMaxEdge && c.h <= kMaxEdge && u64(c.w) * c.h <= limits.maxPixels;
}

bool readPalette(const u8* body, u32 length, Contents& c) {
    if (length == 0 || length % 3 != 0 || length > 3 * 256) return false;
    for (u32 i = 0; i < 256; ++i) {
        // (an index beyond the palette gives black)
        if (i < length / 3) memcpy(c.palette[i], body + size_t(i) * 3, 3);
        c.palette[i][3] = 255;
    }
    c.hasPalette = true;
    return true;
}

// One of a wrong length is passed over: the picture itself is not in doubt.
void readTransparency(const u8* body, u32 length, Contents& c) {
    if (c.colour == kPalette) {
        for (u32 i = 0; i < length && i < 256; ++i)
            c.palette[i][3] = body[i];
    } else if ((c.colour == kGrey || c.colour == kRgb) && length == u32(c.channels) * 2) {
        for (int i = 0; i < c.channels; ++i)
            c.clearColour[i] = be16(body + size_t(i) * 2);
        c.hasClearColour = true;
    }
}

bool readChunks(const u8* data, size_t size, const PngLimits& limits, Contents& c) {
    if (size < sizeof(kSignature) || memcmp(data, kSignature, sizeof(kSignature)) != 0) return false;
    bool first = true;
    for (size_t pos = sizeof(kSignature); size - pos >= kChunkFrame;) {
        const u32 length = be32(data + pos);
        const u8* type = data + pos + 4;
        const u8* body = data + pos + 8;
        if (length > size - pos - kChunkFrame) return false;
        const auto is = [&](const char* name) {
            return memcmp(type, name, 4) == 0;
        };
        // A capital first letter marks what no reader may pass over; of the rest, one kind is used here.
        const bool critical = !(type[0] & 0x20);
        if ((critical || is("tRNS")) && crc32(type, size_t(length) + 4) != be32(body + length)) return false;
        if (first != is("IHDR")) return false;   // the header comes first, and once
        if (first) {
            if (!readHeader(body, length, limits, c)) return false;
            first = false;
        } else if (is("PLTE")) {
            if (c.hasPalette || !c.zlib.empty() || !readPalette(body, length, c)) return false;
        } else if (is("tRNS")) {
            readTransparency(body, length, c);
        } else if (is("IDAT")) {
            c.zlib.insert(c.zlib.end(), body, body + length);
        } else if (is("IEND")) {
            return !c.zlib.empty() && (c.colour != kPalette || c.hasPalette);
        } else if (critical) {
            return false;
        }
        pos += size_t(length) + kChunkFrame;
    }
    return false;   // cut short: there is no end mark
}

// Undoes the row filters in place. `raw`: rows of one filter byte and `rowBytes` bytes each.
bool unfilter(std::vector<u8>& raw, size_t rowBytes, u32 rows, size_t pixelBytes) {
    const std::vector<u8> above(rowBytes, 0);   // the row before the first one
    const u8* prev = above.data();
    for (u32 y = 0; y < rows; ++y) {
        u8* cur = raw.data() + y * (rowBytes + 1);
        const u8 filter = *cur++;
        if (filter > 4) return false;
        for (size_t i = 0; i < rowBytes; ++i) {
            const int a = i >= pixelBytes ? cur[i - pixelBytes] : 0, b = prev[i],
                      c = i >= pixelBytes ? prev[i - pixelBytes] : 0;
            int predicted = 0;
            switch (filter) {
                case 1: predicted = a; break;
                case 2: predicted = b; break;
                case 3: predicted = (a + b) / 2; break;
                case 4: {   // Paeth: whichever neighbour is closest to a + b - c
                    const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                    predicted = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                    break;
                }
                default: break;
            }
            cur[i] = u8(cur[i] + predicted);
        }
        prev = cur;
    }
    return true;
}

// A sample as it is stored, and the same on a scale from 0 to 255.
u32 sampleAt(const u8* row, size_t index, int depth) {
    if (depth == 8) return row[index];
    if (depth == 16) return be16(row + index * 2);
    const size_t bit = index * depth;
    return u32(row[bit / 8]) >> (8 - depth - bit % 8) & ((1u << depth) - 1);
}
u8 toByte(u32 sample, int depth) {
    if (depth == 8) return u8(sample);
    if (depth == 16) return u8(sample >> 8);
    return u8(sample * 255 / ((1u << depth) - 1));
}

void toBgra(const Contents& c, const std::vector<u8>& raw, std::vector<u8>& bgra) {
    const size_t rowBytes = c.rowBytes();
    bgra.resize(size_t(c.w) * c.h * 4);
    u8* dst = bgra.data();
    for (u32 y = 0; y < c.h; ++y) {
        const u8* row = raw.data() + y * (rowBytes + 1) + 1;
        for (u32 x = 0; x < c.w; ++x, dst += 4) {
            u32 sample[4] = {};
            for (int i = 0; i < c.channels; ++i)
                sample[i] = sampleAt(row, size_t(x) * c.channels + i, c.depth);
            u8 r, g, b, a = 255;
            if (c.colour == kPalette) {
                const u8* entry = c.palette[sample[0]];
                r = entry[0];
                g = entry[1];
                b = entry[2];
                a = entry[3];
            } else if (c.colour == kGrey || c.colour == kGreyAlpha) {
                r = g = b = toByte(sample[0], c.depth);
                if (c.colour == kGreyAlpha) a = toByte(sample[1], c.depth);
            } else {
                r = toByte(sample[0], c.depth);
                g = toByte(sample[1], c.depth);
                b = toByte(sample[2], c.depth);
                if (c.colour == kRgba) a = toByte(sample[3], c.depth);
            }
            if (c.hasClearColour && sample[0] == c.clearColour[0] &&
                (c.channels == 1 || (sample[1] == c.clearColour[1] && sample[2] == c.clearColour[2])))
                a = 0;
            dst[0] = u8((b * a + 127) / 255);
            dst[1] = u8((g * a + 127) / 255);
            dst[2] = u8((r * a + 127) / 255);
            dst[3] = a;
        }
    }
}

bool decode(const u8* data, size_t size, const PngLimits& limits, PngImage& out) {
    Contents c;
    if (!readChunks(data, size, limits, c)) return false;
    const size_t expected = (c.rowBytes() + 1) * c.h;
    std::vector<u8> raw;
    // The buffer grows with what really comes out: the header alone must not cost memory.
    raw.reserve(std::min(expected + kInflateSlack, c.zlib.size() * 4));
    if (!unzip(c.zlib, raw, expected + kInflateSlack) || raw.size() < expected) return false;
    std::vector<u8>().swap(c.zlib);   // not needed while the picture takes its memory
    if (!unfilter(raw, c.rowBytes(), c.h, c.pixelBytes())) return false;
    toBgra(c, raw, out.bgra);
    out.w = int(c.w);
    out.h = int(c.h);
    return true;
}

// ================================================================ writing
// Deflate writer: fixed Huffman codes, and matches against two places only: the pixel to the left
// (three bytes back) and the row above (a row's length back). Tiny, and very effective on UI
// screenshots, which are mostly flat colour.
struct Deflater {
    std::vector<u8>& out;
    u32 buf = 0;
    int cnt = 0;

    void bits(u32 v, int n) {   // LSB first
        buf |= v << cnt;
        cnt += n;
        while (cnt >= 8) {
            out.push_back(u8(buf));
            buf >>= 8;
            cnt -= 8;
        }
    }
    void code(u32 c, int n) {   // Huffman codes go MSB first
        u32 r = 0;
        for (int i = 0; i < n; ++i)
            r |= ((c >> i) & 1) << (n - 1 - i);
        bits(r, n);
    }
    void literal(u32 v) {
        if (v < 144)
            code(0x30 + v, 8);
        else
            code(0x190 + (v - 144), 9);
    }
    void symbol(int s) {   // 256..287
        if (s < 280)
            code(u32(s - 256), 7);
        else
            code(0xC0 + u32(s - 280), 8);
    }
    void match(int len, int dist) {
        int li = kLengthCodes - 1;
        while (kLengthBase[li] > len)
            --li;
        symbol(kFirstLength + li);
        if (kLengthExtra[li]) bits(u32(len - kLengthBase[li]), kLengthExtra[li]);
        int di = kDistanceCodes - 1;
        while (kDistanceBase[di] > dist)
            --di;
        code(u32(di), 5);
        if (kDistanceExtra[di]) bits(u32(dist - kDistanceBase[di]), kDistanceExtra[di]);
    }
    void finish() {
        symbol(kEndOfBlock);
        if (cnt) bits(0, 8 - cnt);
    }
};

void writeChunk(std::vector<u8>& out, const char* type, const u8* data, size_t n) {
    put32(out, u32(n));
    const size_t start = out.size();
    const u8* const name = reinterpret_cast<const u8*>(type);
    out.insert(out.end(), name, name + 4);
    if (n) out.insert(out.end(), data, data + n);
    put32(out, crc32(out.data() + start, out.size() - start));
}

// Raw scanlines: filter byte 0, then RGB.
std::vector<u8> scanlines(const u32* pixels, int w, int h, int stride) {
    const size_t rowLen = size_t(w) * 3 + 1;
    std::vector<u8> raw(rowLen * h);
    u8* d = raw.data();
    for (int y = 0; y < h; ++y) {
        const u32* s = pixels + size_t(y) * stride;
        *d++ = 0;
        for (int x = 0; x < w; ++x) {
            const u32 px = s[x];
            *d++ = u8(px >> 16);
            *d++ = u8(px >> 8);
            *d++ = u8(px);
        }
    }
    return raw;
}

std::vector<u8> zip(const std::vector<u8>& raw, size_t rowLen) {
    std::vector<u8> z;
    z.reserve(raw.size() / 8 + 1024);
    z.push_back(0x78);   // zlib header: deflate, no dictionary
    z.push_back(0x01);
    Deflater d{z};
    d.bits(1, 1);   // final block
    d.bits(1, 2);   // fixed Huffman
    const size_t n = raw.size();
    for (size_t i = 0; i < n;) {
        size_t best = 0, bestDist = 0;
        for (const size_t dist : {size_t(3), rowLen}) {
            if (i < dist || dist > size_t(kMaxDistance)) continue;
            size_t len = 0;
            while (len < size_t(kMaxMatch) && i + len < n && raw[i + len] == raw[i + len - dist])
                ++len;
            if (len > best) {
                best = len;
                bestDist = dist;
            }
        }
        if (best >= size_t(kMinMatch)) {
            d.match(int(best), int(bestDist));
            i += best;
        } else {
            d.literal(raw[i]);
            ++i;
        }
    }
    d.finish();
    put32(z, adler32(raw));
    return z;
}

}   // namespace

// ================================================================ decode
bool pngDecode(const u8* data, size_t size, PngImage& out, const PngLimits& limits) {
    out = {};
    if (!data) return false;
    try {
        if (decode(data, size, limits, out)) return true;
    } catch (const std::bad_alloc&) {
        // An image there is no memory for is an image that cannot be shown.
    }
    out = {};
    return false;
}

bool pngDecodeFile(const wchar_t* path, PngImage& out, const PngLimits& limits) {
    out = {};
    try {
        const Handle f = openForReading(path);
        LARGE_INTEGER size{};
        if (!f || !GetFileSizeEx(f.get(), &size) || size.QuadPart < kMinFileBytes || size.QuadPart > kMaxFileBytes)
            return false;
        std::vector<u8> data(size_t(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f.get(), data.data(), DWORD(data.size()), &got, nullptr) || got != data.size()) return false;
        return pngDecode(data.data(), data.size(), out, limits);
    } catch (const std::bad_alloc&) {
        return false;
    }
}

// ================================================================ encode
bool pngEncode(const u32* pixels, int w, int h, int stride, std::vector<u8>& out) {
    out.clear();
    if (!pixels || w <= 0 || h <= 0 || stride < w || u64(w) * u64(h) > kMaxPixelsWritten) return false;
    try {
        const std::vector<u8> z = zip(scanlines(pixels, w, h, stride), size_t(w) * 3 + 1);
        std::vector<u8> header;
        put32(header, u32(w));
        put32(header, u32(h));
        for (const u8 v :
             {u8(8) /*bits per sample*/, u8(kRgb), u8(0) /*compression*/, u8(0) /*filter*/, u8(0) /*not interlaced*/})
            header.push_back(v);
        out.assign(kSignature, kSignature + sizeof(kSignature));
        writeChunk(out, "IHDR", header.data(), header.size());
        writeChunk(out, "IDAT", z.data(), z.size());
        writeChunk(out, "IEND", nullptr, 0);
        return true;
    } catch (const std::bad_alloc&) {
        out.clear();
        return false;
    }
}

// A row at a time: what it needs is two rows of the picture and a piece of the file, whatever the size
// of the picture, so that one can still be saved when there is hardly any memory left. (pngEncode,
// which makes the whole file in memory, finds matches that run on into the next row; this does not,
// and its files are a little larger for it.)
bool pngWriteFile(const wchar_t* path, const u32* pixels, int w, int h, int stride) {
    constexpr size_t kPieceBytes = 64 * 1024;   // of compressed data, written as one chunk of the file
    if (!path || !pixels || w <= 0 || h <= 0 || stride < w || u64(w) * u64(h) > kMaxPixelsWritten) return false;
    try {
        // Beside the target under a name of its own; it takes the target's place when it is
        // complete. A full disk then costs the new picture, not the old one as well.
        const std::wstring target = longPath(path), fresh = longPath(path + format(L".%lx.tmp", GetCurrentProcessId()));
        DeleteFileW(fresh.c_str());   // (left behind by a process that had the same id)
        Handle f(CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!f) return false;
        bool done = true;
        const auto write = [&](const u8* data, size_t n) {
            DWORD written = 0;
            done = done && WriteFile(f.get(), data, DWORD(n), &written, nullptr) && written == n;
        };
        std::vector<u8> piece;   // a chunk, as it goes into the file
        const auto chunk = [&](const char* type, const u8* data, size_t n) {
            piece.clear();
            writeChunk(piece, type, data, n);
            write(piece.data(), piece.size());
        };
        write(kSignature, sizeof(kSignature));
        std::vector<u8> header;
        put32(header, u32(w));
        put32(header, u32(h));
        for (const u8 v :
             {u8(8) /*bits per sample*/, u8(kRgb), u8(0) /*compression*/, u8(0) /*filter*/, u8(0) /*not interlaced*/})
            header.push_back(v);
        chunk("IHDR", header.data(), header.size());

        const size_t rowLen = size_t(w) * 3 + 1;
        std::vector<u8> rows(rowLen * 2);   // the scanline above, then this one: all a match can reach back to
        u8* const row = rows.data() + rowLen;
        std::vector<u8> z;
        z.reserve(kPieceBytes + rowLen * 2 + 64);
        z.push_back(0x78);   // zlib header: deflate, no dictionary
        z.push_back(0x01);
        Deflater d{z};
        d.bits(1, 1);             // final block
        d.bits(1, 2);             // fixed Huffman
        u32 sumA = 1, sumB = 0;   // Adler-32 of all scanlines, as it goes
        for (int y = 0; y < h && done; ++y) {
            const u32* s = pixels + size_t(y) * stride;
            u8* to = row;
            *to++ = 0;   // filter: none
            for (int x = 0; x < w; ++x) {
                const u32 px = s[x];
                *to++ = u8(px >> 16);
                *to++ = u8(px >> 8);
                *to++ = u8(px);
            }
            for (size_t i = 0; i < rowLen; ++i) {
                sumA = (sumA + row[i]) % 65521;
                sumB = (sumB + sumA) % 65521;
            }
            for (size_t i = 0; i < rowLen;) {
                size_t best = 0, bestDist = 0;
                for (const size_t dist : {size_t(3), rowLen}) {
                    // (In the first scanline there is nothing above, and nothing before its first bytes.)
                    if (dist > size_t(kMaxDistance) || (y == 0 && i < dist)) continue;
                    size_t len = 0;
                    while (len < size_t(kMaxMatch) && i + len < rowLen && row[i + len] == *(row + i + len - dist))
                        ++len;
                    if (len > best) {
                        best = len;
                        bestDist = dist;
                    }
                }
                if (best >= size_t(kMinMatch)) {
                    d.match(int(best), int(bestDist));
                    i += best;
                } else {
                    d.literal(row[i]);
                    ++i;
                }
            }
            // (whole bytes only: the bits of an unfinished one are still with the writer)
            if (z.size() >= kPieceBytes) {
                chunk("IDAT", z.data(), z.size());
                z.clear();
            }
            memcpy(rows.data(), row, rowLen);
        }
        d.finish();
        put32(z, (sumB << 16) | sumA);
        chunk("IDAT", z.data(), z.size());
        chunk("IEND", nullptr, 0);
        f.reset();
        if (done && MoveFileExW(fresh.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        DeleteFileW(fresh.c_str());
    } catch (const std::bad_alloc&) {
        // Falls through: nothing was written.
    }
    return false;
}

}   // namespace tw
