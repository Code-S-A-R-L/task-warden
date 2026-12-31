// Tests for core/png: the reader and the writer against each other, the reader against images built
// byte by byte (tests/samples.h), and the reader against damaged ones (it is fed logos of installed
// packages, which anybody may have written). Everything is made up in memory and in a temporary folder.
#include "harness.h"
#include "samples.h"

#include "core/png.h"

using namespace tests;
using namespace samples;

namespace {

bool decode(const Bytes& png, PngImage& out) {
    // From a block of exactly this size, so that a read past the end is a read past the end.
    const std::unique_ptr<u8[]> exact(new u8[png.empty() ? 1 : png.size()]);
    if (!png.empty()) memcpy(exact.get(), png.data(), png.size());
    return pngDecode(exact.get(), png.size(), out);
}
bool refused(const Bytes& png) {
    PngImage out;
    return !decode(png, out);
}

u8 premultiplied(u32 c, u32 a) {
    return static_cast<u8>((c * a + 127) / 255);
}

std::wstring pixelText(const PngImage& img, int x, int y) {
    const size_t at = (static_cast<size_t>(y) * img.w + x) * 4;
    if (at + 4 > img.bgra.size()) return L"(outside)";
    return format(L"b=%u g=%u r=%u a=%u", img.bgra[at], img.bgra[at + 1], img.bgra[at + 2], img.bgra[at + 3]);
}
bool pixelIs(const PngImage& img, int x, int y, u8 r, u8 g, u8 b, u8 a) {
    const size_t at = (static_cast<size_t>(y) * img.w + x) * 4;
    return at + 4 <= img.bgra.size() && img.bgra[at] == premultiplied(b, a) &&
           img.bgra[at + 1] == premultiplied(g, a) && img.bgra[at + 2] == premultiplied(r, a) && img.bgra[at + 3] == a;
}

// ---------------------------------------------------------------- writer, then reader
void testRoundTrip() {
    struct Size {
        int w, h, stride;
    };
    Random random(1);
    int images = 0, wrong = 0, badFiles = 0;
    for (const Size& s : {Size{1, 1, 1}, Size{3, 2, 3}, Size{17, 9, 20}, Size{1, 300, 1}, Size{300, 1, 300},
                          Size{640, 48, 700}, Size{4096, 3, 4096}}) {
        for (int pattern = 0; pattern < 5; ++pattern) {
            // (what lies beyond the width must not show)
            std::vector<u32> px(static_cast<size_t>(s.stride) * s.h, 0x00FF00FF);
            for (int y = 0; y < s.h; ++y)
                for (int x = 0; x < s.w; ++x) {
                    u32 c = 0;
                    // one colour: the longest matches
                    if (pattern == 0) c = 0x202020;
                    if (pattern == 1)
                        c = static_cast<u32>(x * 3 & 255) << 16 | static_cast<u32>(y * 5 & 255) << 8 |
                            static_cast<u32>((x + y) & 255);
                    // noise: no match at all
                    if (pattern == 2) c = random.next() & 0xFFFFFF;
                    // blocks, as on a screen
                    if (pattern == 3) c = (x / 7 + y / 3) % 2 ? 0x338CED : 0xFFFFFF;
                    // repeats at a distance of two pixels
                    if (pattern == 4) c = x % 2 ? 0x010203 : 0x030201;
                    px[static_cast<size_t>(y) * s.stride + x] = c;
                }
            Bytes png;
            PngImage back;
            ++images;
            if (!pngEncode(px.data(), s.w, s.h, s.stride, png) || !decode(png, back) || back.w != s.w ||
                back.h != s.h || back.bgra.size() != static_cast<size_t>(s.w) * s.h * 4) {
                ++wrong;
                note(L"%dx%d, pattern %d: not written, or not read back", s.w, s.h, pattern);
                continue;
            }
            bool same = true;
            for (int y = 0; y < s.h && same; ++y)
                for (int x = 0; x < s.w && same; ++x) {
                    const u32 c = px[static_cast<size_t>(y) * s.stride + x];
                    same =
                        pixelIs(back, x, y, static_cast<u8>(c >> 16), static_cast<u8>(c >> 8), static_cast<u8>(c), 255);
                    if (!same)
                        note(L"%dx%d, pattern %d: pixel %d,%d is %s, not %06X", s.w, s.h, pattern, x, y,
                             pixelText(back, x, y).c_str(), c);
                }
            wrong += !same;

            // The file itself, by its own rules: every chunk inside the file, with the right checksum.
            size_t at = 8;
            bool good = png.size() > 8 && !memcmp(png.data(), kSignature, 8), ended = false;
            while (good && !ended) {
                good = at + 12 <= png.size() && readBe32(&png[at]) <= png.size() - at - 12;
                if (!good) break;
                const u32 length = readBe32(&png[at]);
                good = readBe32(&png[at + 8 + length]) == crcOf(&png[at + 4], length + 4);
                ended = !memcmp(&png[at + 4], "IEND", 4);
                at += static_cast<size_t>(length) + 12;
            }
            badFiles += !(good && ended && at == png.size());
        }
    }
    expect(wrong == 0, L"every image that is written reads back the same", format(L"%d of %d differ", wrong, images));
    expect(badFiles == 0, L"every file written has whole chunks with right checksums and ends with IEND",
           format(L"%d of %d", badFiles, images));

    Bytes png;
    const u32 one = 0;
    CHECK(!pngEncode(nullptr, 1, 1, 1, png));
    CHECK(!pngEncode(&one, 0, 1, 1, png) && !pngEncode(&one, 1, 0, 1, png) && !pngEncode(&one, -1, 1, 1, png));
    CHECK(!pngEncode(&one, 2, 1, 1, png));   // rows that overlap
}

// ---------------------------------------------------------------- every kind of pixel
void testPixelFormats() {
    PngImage img;
    // Greyscale: 0 is black, the largest value is white, whatever the number of bits.
    CHECK(decode(image({.w = 9, .h = 1, .depth = 1, .colour = kGrey}, stored({0, 0b10100000, 0b10000000})), img) &&
          pixelIs(img, 0, 0, 255, 255, 255, 255) && pixelIs(img, 1, 0, 0, 0, 0, 255) &&
          pixelIs(img, 2, 0, 255, 255, 255, 255) && pixelIs(img, 8, 0, 255, 255, 255, 255));
    CHECK(decode(image({.w = 5, .h = 1, .depth = 2, .colour = kGrey}, stored({0, 0b00011011, 0b10000000})), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 255) && pixelIs(img, 1, 0, 85, 85, 85, 255) &&
          pixelIs(img, 2, 0, 170, 170, 170, 255) && pixelIs(img, 3, 0, 255, 255, 255, 255) &&
          pixelIs(img, 4, 0, 170, 170, 170, 255));
    CHECK(decode(image({.w = 3, .h = 1, .depth = 4, .colour = kGrey}, stored({0, 0x0F, 0x80})), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 255) && pixelIs(img, 1, 0, 255, 255, 255, 255) &&
          pixelIs(img, 2, 0, 136, 136, 136, 255));
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kGrey}, stored({0, 7, 200})), img) &&
          pixelIs(img, 0, 0, 7, 7, 7, 255) && pixelIs(img, 1, 0, 200, 200, 200, 255));
    CHECK(decode(image({.w = 1, .h = 1, .depth = 16, .colour = kGrey}, stored({0, 0xAB, 0xCD})), img) &&
          pixelIs(img, 0, 0, 0xAB, 0xAB, 0xAB, 255));
    // Colour: red first in the file, blue first in memory.
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kRgb}, stored({0, 10, 20, 30, 40, 50, 60})), img) &&
          pixelIs(img, 0, 0, 10, 20, 30, 255) && pixelIs(img, 1, 0, 40, 50, 60, 255));
    CHECK(decode(image({.w = 1, .h = 1, .depth = 16, .colour = kRgb}, stored({0, 10, 1, 20, 2, 30, 3})), img) &&
          pixelIs(img, 0, 0, 10, 20, 30, 255));
    // With transparency: the result is premultiplied.
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kGreyAlpha}, stored({0, 200, 128, 200, 0})), img) &&
          pixelIs(img, 0, 0, 200, 200, 200, 128) && pixelIs(img, 1, 0, 0, 0, 0, 0));
    CHECK(decode(image({.w = 1, .h = 1, .depth = 16, .colour = kGreyAlpha}, stored({0, 200, 1, 128, 2})), img) &&
          pixelIs(img, 0, 0, 200, 200, 200, 128));
    CHECK(decode(image({.w = 1, .h = 1, .depth = 8, .colour = kRgba}, stored({0, 250, 100, 50, 77})), img) &&
          pixelIs(img, 0, 0, 250, 100, 50, 77));
    CHECK(
        decode(image({.w = 1, .h = 1, .depth = 16, .colour = kRgba}, stored({0, 250, 9, 100, 9, 50, 9, 77, 9})), img) &&
        pixelIs(img, 0, 0, 250, 100, 50, 77));
    // A palette, with the transparency of its first entries.
    const Bytes palette{1, 2, 3, 100, 110, 120, 200, 210, 220, 255, 0, 0}, see{255, 128, 0};
    CHECK(decode(image({.w = 4, .h = 1, .depth = 2, .colour = kPalette}, stored({0, 0b00011011}), palette, see), img) &&
          pixelIs(img, 0, 0, 1, 2, 3, 255) && pixelIs(img, 1, 0, 100, 110, 120, 128) &&
          pixelIs(img, 2, 0, 200, 210, 220, 0) && pixelIs(img, 3, 0, 255, 0, 0, 255));
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kPalette}, stored({0, 3, 1}), palette, see), img) &&
          pixelIs(img, 0, 0, 255, 0, 0, 255) && pixelIs(img, 1, 0, 100, 110, 120, 128));
    // One colour that stands for "transparent", in images that have no other transparency.
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kRgb}, stored({0, 10, 20, 30, 10, 20, 31}), {},
                       {0, 10, 0, 20, 0, 30}),
                 img) &&
          pixelIs(img, 0, 0, 10, 20, 30, 0) && pixelIs(img, 1, 0, 10, 20, 31, 255));
    CHECK(decode(image({.w = 3, .h = 1, .depth = 4, .colour = kGrey}, stored({0, 0x0F, 0x80}), {}, {0, 15}), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 255) && pixelIs(img, 1, 0, 0, 0, 0, 0));
    CHECK(decode(image({.w = 2, .h = 1, .depth = 1, .colour = kGrey}, stored({0, 0b01000000}), {}, {0, 1}), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 255) && pixelIs(img, 1, 0, 0, 0, 0, 0));
    CHECK(decode(image({.w = 2, .h = 1, .depth = 8, .colour = kGrey}, stored({0, 7, 8}), {}, {0, 7}), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 0) && pixelIs(img, 1, 0, 8, 8, 8, 255));
    // With 16 bits all of them are compared, also the ones that are not shown.
    CHECK(decode(image({.w = 2, .h = 1, .depth = 16, .colour = kGrey}, stored({0, 9, 1, 9, 2}), {}, {9, 1}), img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 0) && pixelIs(img, 1, 0, 9, 9, 9, 255));
    CHECK(decode(image({.w = 2, .h = 1, .depth = 16, .colour = kRgb},
                       stored({0, 10, 1, 20, 2, 30, 3, 10, 1, 20, 2, 30, 4}), {}, {10, 1, 20, 2, 30, 3}),
                 img) &&
          pixelIs(img, 0, 0, 0, 0, 0, 0) && pixelIs(img, 1, 0, 10, 20, 30, 255));
}

// Each row may be written as differences to its neighbours, in five ways.
void testFilters() {
    constexpr int w = 13, h = 11;
    Random random(2);
    Bytes plain(static_cast<size_t>(w) * h * 4);
    for (u8& v : plain)
        v = random.byte();
    for (int filter = 0; filter <= 5; ++filter) {   // 5: a different one in every row
        Bytes rows;
        for (int y = 0; y < h; ++y) {
            const int kind = filter == 5 ? y % 5 : filter;
            rows.push_back(static_cast<u8>(kind));
            for (int i = 0; i < w * 4; ++i) {
                const auto at = [&](int row, int byte) {
                    return row < 0 || byte < 0 ? 0 : static_cast<int>(plain[static_cast<size_t>(row) * w * 4 + byte]);
                };
                const int left = at(y, i - 4), up = at(y - 1, i), corner = i < 4 ? 0 : at(y - 1, i - 4);
                int predicted = 0;
                if (kind == 1) predicted = left;
                if (kind == 2) predicted = up;
                if (kind == 3) predicted = (left + up) / 2;
                if (kind == 4) {
                    const int p = left + up - corner, a = std::abs(p - left), b = std::abs(p - up),
                              c = std::abs(p - corner);
                    predicted = a <= b && a <= c ? left : b <= c ? up : corner;
                }
                rows.push_back(static_cast<u8>(at(y, i) - predicted));
            }
        }
        PngImage img;
        bool same = decode(image({.w = w, .h = h, .depth = 8, .colour = kRgba}, stored(rows)), img);
        for (int y = 0; y < h && same; ++y)
            for (int x = 0; x < w && same; ++x) {
                const u8* p = &plain[(static_cast<size_t>(y) * w + x) * 4];
                same = pixelIs(img, x, y, p[0], p[1], p[2], p[3]);
            }
        expect(same, filter == 5 ? std::wstring(L"rows with different filters are read")
                                 : format(L"row filter %d is undone", filter));
    }
    CHECK(refused(image({.w = 1, .h = 1, .depth = 8, .colour = kRgb}, stored({5, 1, 2, 3}))));   // there is no filter 5
}

// ---------------------------------------------------------------- damaged and hostile files
void testHeaders() {
    const Bytes row{0, 1, 2, 3};
    CHECK(!refused(image({}, stored(row))));   // the plain one is fine: what follows fails for the reason given
    CHECK(refused({}));
    CHECK(refused(Bytes(kSignature, kSignature + 8)));
    {
        Bytes png = image({}, stored(row));
        png[1] = 'p';
        CHECK(refused(png));
    }
    CHECK(refused(image({.w = 0}, stored(row))) && refused(image({.h = 0}, stored(row))));
    CHECK(refused(image({.w = 0x7FFFFFFF, .h = 0x7FFFFFFF}, stored(row))) &&
          refused(image({.w = 0xFFFFFFFF, .h = 1}, stored(row))));
    CHECK(refused(image({.w = 4097}, stored(row))) && refused(image({.h = 4097}, stored(row))));
    // A header that promises far more than the file holds.
    CHECK(refused(image({.w = 4096, .h = 4096, .depth = 16, .colour = kRgba}, stored(row))));
    for (const u8 colour : {u8(1), u8(5), u8(7), u8(255)})
        expect(refused(image({.colour = colour}, stored(row))), format(L"colour type %u is refused", colour));
    for (const u8 depth : {u8(0), u8(3), u8(7), u8(9), u8(32), u8(255)})
        expect(refused(image({.depth = depth, .colour = kGrey}, stored(row))),
               format(L"%u bits per sample are refused", depth));
    for (const u8 depth : {u8(1), u8(2), u8(4)})
        expect(refused(image({.depth = depth, .colour = kRgb}, stored(row))),
               format(L"%u bits per sample are refused for RGB", depth));
    CHECK(refused(image({.depth = 16, .colour = kPalette}, stored({0, 0, 0}), {1, 2, 3})));
    CHECK(refused(image({.compression = 1}, stored(row))));
    CHECK(refused(image({.filter = 1}, stored(row))));
    CHECK(refused(image({.interlace = 1}, stored(row))));

    // No header, a short one, no data.
    Bytes noHeader(kSignature, kSignature + 8);
    addChunk(noHeader, "IDAT", stored(row));
    addChunk(noHeader, "IEND", {});
    CHECK(refused(noHeader));
    Bytes shortHeader(kSignature, kSignature + 8);
    addChunk(shortHeader, "IHDR", {0, 0, 0, 1, 0, 0, 0, 1, 8, 2});
    addChunk(shortHeader, "IDAT", stored(row));
    addChunk(shortHeader, "IEND", {});
    CHECK(refused(shortHeader));
    Bytes noData(kSignature, kSignature + 8);
    addChunk(noData, "IHDR", headerBody({}));
    addChunk(noData, "IEND", {});
    CHECK(refused(noData));

    // A chunk that claims to be longer than the file.
    for (const u32 length : {0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0xFFFFFFF4u, 1000u}) {
        Bytes png = image({}, stored(row));
        const size_t idat = 8 + 12 + 13;
        for (int i = 0; i < 4; ++i)
            png[idat + static_cast<size_t>(i)] = static_cast<u8>(length >> (24 - 8 * i));
        expect(refused(png), format(L"a chunk length of 0x%08X in a file of %zu bytes is refused", length, png.size()));
    }
    // A checksum that does not fit: of a chunk, and of the data once unpacked.
    // the header's own checksum; a byte of the picture data
    for (const size_t at : {size_t(8 + 8 + 13), size_t(8 + 12 + 13 + 8 + 2)}) {
        Bytes png = image({}, stored(row));
        png[at] ^= 1;
        expect(refused(png), format(L"byte %zu changed, and no checksum with it: refused", at));
    }
    {
        Bytes zlib = stored(row);
        zlib.back() ^= 1;
        CHECK(refused(image({}, zlib)));
    }
    // A chunk that a reader may pass over does not make the picture bad, whatever is wrong with it.
    {
        Bytes png(kSignature, kSignature + 8);
        addChunk(png, "IHDR", headerBody({}));
        addChunk(png, "tEXt", {'a', 0, 'b'});
        png.back() ^= 1;   // (the last byte of its checksum)
        addChunk(png, "IDAT", stored(row));
        addChunk(png, "IEND", {});
        CHECK(!refused(png));
    }
    // Without its end, without the palette it needs, and with the header twice.
    {
        Bytes png = image({}, stored(row));
        png.resize(png.size() - 12);
        CHECK(refused(png));
        CHECK(refused(image({.colour = kPalette}, stored({0, 0}))));
        Bytes twice(kSignature, kSignature + 8);
        for (int i = 0; i < 2; ++i)
            addChunk(twice, "IHDR", headerBody({}));
        addChunk(twice, "IDAT", stored(row));
        addChunk(twice, "IEND", {});
        CHECK(refused(twice));
    }
    // A palette index beyond the palette, and a transparency list longer than any palette.
    PngImage img;
    if (decode(image({.w = 1, .h = 1, .depth = 8, .colour = kPalette}, stored({0, 200}), {1, 2, 3}, Bytes(1000, 9)),
               img))
        CHECK(img.bgra.size() == 4);
    else
        CHECK(img.bgra.empty());
}

void testCompression() {
    const Header rgb{};   // one pixel: four bytes with the filter
    const auto z = [](std::initializer_list<int> body) {
        Bytes b{0x78, 0x01};
        for (const int v : body)
            b.push_back(static_cast<u8>(v));
        return b;
    };
    // The two bytes in front: another method, a check that does not fit, a dictionary nobody has.
    // (the first and the last are multiples of 31, as they have to be)
    for (const u32 front : {0x7709u, 0x7802u, 0x7820u}) {
        Bytes data = stored({0, 1, 2, 3});
        data[0] = static_cast<u8>(front >> 8);
        data[1] = static_cast<u8>(front);
        expect(refused(image(rgb, data)),
               format(L"data that begins with %04X is refused (remainder %u)", front, front % 31));
    }
    CHECK(refused(image(rgb, z({}))));   // nothing after the header
    // a kind of block that does not exist
    CHECK(refused(image(rgb, z({0x07, 0, 0, 0, 0, 0}))));
    // stored: the length and its complement disagree
    CHECK(refused(image(rgb, z({0x01, 4, 0, 0xFB, 0xFE, 0, 1, 2, 3}))));
    CHECK(refused(image(rgb, z({0x01, 0xFF, 0xFF, 0x00, 0x00, 0, 1, 2, 3}))));   // stored: longer than the data
    CHECK(refused(image(rgb, z({0x01, 4, 0, 0xFB, 0xFF, 0, 1, 2}))));            // stored: one byte short
    // complete, but less than the image needs
    CHECK(refused(image(rgb, z({0x01, 3, 0, 0xFC, 0xFF, 0, 1, 2, 0, 0, 0, 0}))));
    // an empty block and nothing else
    CHECK(refused(image(rgb, z({0x03, 0x00, 0, 0, 0, 1}))));
    // Fixed codes: a match that reaches back before the start of the data (length 3, distance 1).
    CHECK(refused(image(rgb, z({0x03, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00}))));
    // Own codes: more literal codes than there are; code lengths that need more room than there is.
    CHECK(refused(image(rgb, z({0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}))));
    CHECK(refused(image(
        rgb, z({0x05, 0xE0, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24}))));

    // Data that unpacks to far more than the image can hold must be given up, not stored.
    {
        const std::vector<u32> flat(static_cast<size_t>(4096) * 2000, 0);
        Bytes big;
        CHECK(pngEncode(flat.data(), 4096, 2000, 4096, big));
        // Its picture data under a header that says 1x1.
        const size_t idat = 8 + 12 + 13;
        const u32 length = readBe32(&big[idat]);
        const Bytes data(big.begin() + static_cast<ptrdiff_t>(idat + 8),
                         big.begin() + static_cast<ptrdiff_t>(idat + 8 + length));
        note(L"%zu bytes that unpack to 24 MB, for an image of one pixel", data.size());
        CHECK(refused(image(rgb, data)));
    }

    // Noise in place of the compressed data.
    Random random(3);
    int accepted = 0, malformed = 0;
    for (int round = 0; round < 4000; ++round) {
        Bytes noise{0x78, 0x01};
        const u32 length = 4 + random.below(120);
        for (u32 i = 0; i < length; ++i)
            noise.push_back(random.byte());
        // each kind of block in turn
        noise[2] = static_cast<u8>((noise[2] & 0xF8) | (round % 3 == 0 ? 3 : round % 3 == 1 ? 5 : 1));
        PngImage img;
        if (decode(image({.w = 3, .h = 3}, noise), img)) {
            ++accepted;
            malformed += img.w != 3 || img.h != 3 || img.bgra.size() != 36;
        }
    }
    expect(malformed == 0, L"4000 images with noise for data: each is refused or gives a whole image",
           format(L"%d accepted, %d of them wrong", accepted, malformed));
}

void testDamage() {
    std::vector<u32> px(40 * 30);
    Random random(4);
    for (size_t i = 0; i < px.size(); ++i)
        px[i] = i / 40 % 3 ? 0x338CED : random.next() & 0xFFFFFF;
    Bytes good;
    if (!CHECK(pngEncode(px.data(), 40, 30, 40, good)) || !CHECK(!refused(good))) return;
    // Cut short anywhere before the end of the picture data.
    const size_t idat = 8 + 12 + 13, dataEnd = idat + 12 + readBe32(&good[idat]);
    int accepted = 0;
    for (size_t n = 0; n < dataEnd; ++n)
        accepted += !refused(Bytes(good.begin(), good.begin() + static_cast<ptrdiff_t>(n)));
    expect(accepted == 0, L"a file cut short is refused, wherever it is cut",
           format(L"%d of %zu lengths were accepted", accepted, dataEnd));
    // A few bytes changed anywhere: refused, or a whole image of the size it then says it has.
    int malformed = 0, read = 0;
    for (int round = 0; round < 4000; ++round) {
        Bytes bad = good;
        for (u32 n = 1 + random.below(4); n > 0; --n)
            bad[random.below(static_cast<u32>(bad.size()))] ^= static_cast<u8>(1u << random.below(8));
        PngImage img;
        if (!decode(bad, img)) continue;
        ++read;
        malformed += img.w <= 0 || img.h <= 0 || img.w > 4096 || img.h > 4096 ||
                     img.bgra.size() != static_cast<size_t>(img.w) * img.h * 4;
    }
    expect(malformed == 0, L"4000 damaged files: each is refused or gives a whole image",
           format(L"%d accepted, %d of them wrong", read, malformed));
}

// ---------------------------------------------------------------- files
void testFiles() {
    const TempFolder folder(L"png");
    const std::vector<u32> px{0x112233, 0x445566, 0x778899, 0xAABBCC, 0xDDEEFF, 0x010203};
    const std::wstring path = folder.file(L"small.png");
    PngImage img;
    CHECK(pngWriteFile(path.c_str(), px.data(), 3, 2, 3) && pngDecodeFile(path.c_str(), img));
    CHECK(img.w == 3 && img.h == 2 && pixelIs(img, 0, 0, 0x11, 0x22, 0x33, 255) &&
          pixelIs(img, 2, 1, 0x01, 0x02, 0x03, 255));
    CHECK(!pngWriteFile((folder.path() + L"\\no such folder\\x.png").c_str(), px.data(), 3, 2, 3));
    // An image that is there already is replaced as a whole or not at all, and nothing else is left lying about.
    {
        const std::vector<u8> before = readFile(path);
        const Handle held(CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(held && !pngWriteFile(path.c_str(), px.data(), 2, 2, 3));
        std::vector<u8> after(before.size() + 1);
        DWORD got = 0;
        CHECK(ReadFile(held.get(), after.data(), static_cast<DWORD>(after.size()), &got, nullptr) &&
              got == before.size() && std::equal(before.begin(), before.end(), after.begin()));
    }
    int files = 0;
    WIN32_FIND_DATAW fd;
    const HANDLE find = FindFirstFileW(folder.file(L"*").c_str(), &fd);
    for (BOOL more = find != INVALID_HANDLE_VALUE; more; more = FindNextFileW(find, &fd))
        files += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    expect(files == 1, L"only the image itself is in the folder", format(L"%d files", files));
    // How large an image is taken on is up to whoever asks for it.
    CHECK(!pngDecodeFile(path.c_str(), img, PngLimits{5}) && pngDecodeFile(path.c_str(), img, PngLimits{6}));
    PngImage none;
    CHECK(!pngDecodeFile(folder.file(L"missing.png").c_str(), none));
    CHECK(!pngDecodeFile(folder.path().c_str(), none));   // a folder
    writeFile(folder.file(L"empty.png"), "");
    writeFile(folder.file(L"text.png"), "This is a text file with the wrong name, longer than the smallest image.");
    CHECK(!pngDecodeFile(folder.file(L"empty.png").c_str(), none) &&
          !pngDecodeFile(folder.file(L"text.png").c_str(), none));
    CHECK(none.w == 0 && none.h == 0 && none.bgra.empty());
}

}   // namespace

int wmain(int argc, wchar_t** argv) {
    return runCases(argc, argv, L"png_test",
                    {{L"round-trip", L"what the writer writes, the reader reads back", testRoundTrip},
                     {L"formats", L"every colour type and number of bits", testPixelFormats},
                     {L"filters", L"the five ways a row can be stored", testFilters},
                     {L"headers", L"headers and chunks that are wrong or lie", testHeaders},
                     {L"compression", L"compressed data that is wrong or lies", testCompression},
                     {L"damage", L"a good file, cut short and with bytes changed", testDamage},
                     {L"files", L"reading and writing files", testFiles}});
}
