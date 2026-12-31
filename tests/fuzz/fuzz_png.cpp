// core/png: the reader of PNG files with its own inflate. It is fed the logos of installed packages and
// the pictures in the icon resources of every program that runs. An input is a PNG file.
#include "fuzz.h"

#include "core/png.h"

using namespace fuzz;

namespace {

// Gives every chunk the checksum it should have. Without that a change to a chunk never gets past the
// comparison, and what lies behind it is never tried.
Bytes withChecksums(const u8* data, size_t size) {
    Bytes b(data, data + size);
    for (size_t at = std::size(samples::kSignature); size >= 12 && at <= size - 12;) {
        const size_t length = samples::readBe32(&b[at]);
        if (length > size - at - 12) break;
        const u32 crc = samples::crcOf(&b[at + 4], length + 4);
        for (size_t i = 0; i < 4; ++i)
            b[at + 8 + length + i] = static_cast<u8>(crc >> (24 - 8 * i));
        at += length + 12;
    }
    return b;
}

void decode(const u8* data, size_t size) {
    constexpr u32 kMostPixels = 256 * 256;   // (small, so that time goes into the reader and not into large images)
    PngImage img;
    if (!pngDecode(data, size, img, PngLimits{kMostPixels})) return;
    require(img.w > 0 && img.h > 0 && static_cast<u64>(img.w) * static_cast<u64>(img.h) <= kMostPixels,
            "an image larger than was asked for");
    require(img.bgra.size() == static_cast<size_t>(img.w) * static_cast<size_t>(img.h) * 4,
            "an image whose pixels do not fit its size");
    for (size_t i = 0; i < img.bgra.size(); i += 4) {
        const u8 alpha = img.bgra[i + 3];
        require(img.bgra[i] <= alpha && img.bgra[i + 1] <= alpha && img.bgra[i + 2] <= alpha,
                "a colour stronger than its opacity");
    }
    fitPixels(img, 16);
    require(img.w == 16 && img.h == 16 && img.bgra.size() == 16 * 16 * 4, "an image that was not made to fit");
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using namespace samples;
    std::vector<Seed> out;
    // What this program's own writer makes: fixed codes, and matches of every length.
    std::vector<u32> px(40 * 30);
    for (size_t i = 0; i < px.size(); ++i)
        px[i] = i / 40 % 3 ? 0x338CEDu : static_cast<u32>(i * 2654435761u) & 0xFFFFFFu;
    Bytes written;
    if (pngEncode(px.data(), 40, 30, 40, written)) out.push_back({"written-by-us", written});
    // Every kind of pixel, and every row filter.
    const Bytes palette{1, 2, 3, 100, 110, 120, 200, 210, 220, 255, 0, 0};
    out.push_back({"grey-1", image({.w = 9, .h = 1, .depth = 1, .colour = kGrey}, stored({0, 0xA0, 0x80}))});
    out.push_back({"grey-2", image({.w = 5, .h = 1, .depth = 2, .colour = kGrey}, stored({0, 0x1B, 0x80}))});
    out.push_back({"grey-4-transparent",
                   image({.w = 3, .h = 1, .depth = 4, .colour = kGrey}, stored({0, 0x0F, 0x80}), {}, {0, 15})});
    out.push_back({"grey-16-transparent",
                   image({.w = 2, .h = 1, .depth = 16, .colour = kGrey}, stored({0, 9, 1, 9, 2}), {}, {9, 1})});
    out.push_back(
        {"rgb-8-transparent", image({.w = 2, .h = 1}, stored({0, 10, 20, 30, 10, 20, 31}), {}, {0, 10, 0, 20, 0, 30})});
    out.push_back({"rgb-16", image({.w = 1, .h = 1, .depth = 16}, stored({0, 10, 1, 20, 2, 30, 3}))});
    out.push_back(
        {"grey-alpha", image({.w = 2, .h = 1, .depth = 8, .colour = kGreyAlpha}, stored({0, 200, 128, 200, 0}))});
    out.push_back({"palette-2",
                   image({.w = 4, .h = 1, .depth = 2, .colour = kPalette}, stored({0, 0x1B}), palette, {255, 128, 0})});
    out.push_back({"palette-beyond", image({.w = 1, .h = 1, .depth = 8, .colour = kPalette}, stored({0, 200}),
                                           {1, 2, 3}, Bytes(300, 9))});
    Bytes rows;
    for (u8 y = 0; y < 10; ++y) {
        rows.push_back(y % 5);
        for (u8 i = 0; i < 6 * 4; ++i)
            rows.push_back(static_cast<u8>(y * 31 + i * 7));
    }
    out.push_back({"rgba-every-filter", image({.w = 6, .h = 10, .depth = 8, .colour = kRgba}, stored(rows))});
    // Deflate: codes of its own (an empty block of them), a kind of block there is none of, a match
    // in front of the start.
    out.push_back({"own-codes", image({}, {0x78, 0x9C, 0x05, 0xC1, 0x81, 0, 0, 0, 0, 0x80, 0x20, 0xB6, 0xFD, 0xA5, 0x56,
                                           0, 0, 0, 1})});
    out.push_back({"too-many-codes",
                   image({}, {0x78, 0x01, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF})});
    out.push_back({"no-such-block", image({}, {0x78, 0x01, 0x07, 0, 0, 0, 0, 0})});
    out.push_back({"match-before-start", image({}, {0x78, 0x01, 0x03, 0x02, 0, 0, 0, 0, 0})});
    // Headers that lie.
    out.push_back({"promises-more", image({.w = 4096, .h = 16, .depth = 16, .colour = kRgba}, stored({0, 1, 2, 3}))});
    out.push_back({"huge", image({.w = 0x7FFFFFFF, .h = 0x7FFFFFFF}, stored({0, 1, 2, 3}))});
    Bytes longChunk = image({}, stored({0, 1, 2, 3}));
    longChunk[8 + 12 + 13] = 0xFF;
    out.push_back({"chunk-of-4-gb", longChunk});
    out.push_back({"signature-only", Bytes(kSignature, kSignature + 8)});
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    decode(data, size);
    const Bytes mended = withChecksums(data, size);
    if (!mended.empty() && memcmp(mended.data(), data, size) != 0) decode(mended.data(), mended.size());
    return 0;
}
