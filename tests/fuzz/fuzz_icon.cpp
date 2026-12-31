// core/fileinfo_iconres: the list of pictures in an icon resource, and what is let through to Windows'
// icon decoder. An input is the size that is wanted (two bytes), the length of the list (two bytes), the
// list, and one picture.
#include "fuzz.h"

#include "core/fileinfo_iconres.h"
#include "core/png.h"

using namespace fuzz;

namespace {

Bytes inputOf(u16 wanted, const Bytes& list, const Bytes& picture) {
    Bytes b;
    samples::put16(b, wanted);
    samples::put16(b, static_cast<u32>(list.size()));
    samples::put(b, list.data(), list.size());
    samples::put(b, picture.data(), picture.size());
    return b;
}

// What Windows' decoder is given: a header it can believe, with all that this header says behind it.
void checkBitmap(const Bytes& picture) {
    BITMAPINFOHEADER h{};
    require(picture.size() > sizeof(h), "a picture without a header is let through");
    memcpy(&h, picture.data(), sizeof(h));
    require(h.biSize == sizeof(h) && h.biPlanes == 1 && h.biCompression == BI_RGB && !h.biSizeImage,
            "a header that was not written anew is let through");
    require(h.biWidth > 0 && h.biWidth <= iconres::kMostEdge && h.biHeight > 0 &&
                h.biHeight <= 2 * iconres::kMostEdge && h.biHeight % 2 == 0,
            "a picture of an impossible size is let through");
    const u64 width = static_cast<u64>(h.biWidth), rows = static_cast<u64>(h.biHeight) / 2, depth = h.biBitCount;
    const u64 colors = h.biClrUsed ? h.biClrUsed : depth <= 8 ? 1ull << depth : 0;
    require(depth <= 32 && colors <= 256, "a picture with impossible colours is let through");
    const u64 needed = sizeof(h) + colors * 4 + ((width * depth + 31) / 32 + (width + 31) / 32) * 4 * rows;
    require(picture.size() == needed, "a picture is let through that is not as long as it says");
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using namespace samples;
    const auto plain = [](int x, int y) {
        return Pixel{static_cast<u8>(x * 16), static_cast<u8>(y * 16), 7, static_cast<u8>(x < 5 ? 0 : 255)};
    };
    const Bytes small = iconFrame(16, plain), large = iconFrame(48, plain),
                list = iconDirectory({{16, small}, {48, large}, {0, {}}}, false);
    std::vector<Seed> out;
    out.push_back({"32-bit", inputOf(32, list, small)});
    out.push_back({"32-bit-large", inputOf(20, list, large)});
    for (const u16 depth : {u16(1), u16(4), u16(8)})
        out.push_back({"palette-" + std::to_string(depth), inputOf(16, list, paletteFrame(16, depth))});
    Bytes noMask = small;
    noMask.resize(noMask.size() - 40);
    out.push_back({"half-a-mask", inputOf(16, list, noMask)});
    std::vector<u32> px(16 * 16, 0x338CEDu);
    Bytes png;
    if (pngEncode(px.data(), 16, 16, 16, png)) out.push_back({"png", inputOf(256, list, png)});
    Bytes many = list;
    many[4] = many[5] = 0xFF;
    out.push_back({"says-65535-pictures", inputOf(16, many, small)});
    Bytes cursor = list;
    cursor[2] = 2;
    out.push_back({"a-cursor", inputOf(16, cursor, small)});
    for (const LONG edge : {0L, -16L, 0x7FFFFFFFL, 1024L, 1025L}) {
        Bytes odd = small;
        memcpy(&odd[offsetof(BITMAPINFOHEADER, biWidth)], &edge, 4);
        out.push_back({"width-" + std::to_string(edge), inputOf(16, list, odd)});
        memcpy(&odd[offsetof(BITMAPINFOHEADER, biHeight)], &edge, 4);
        out.push_back({"edges-" + std::to_string(edge), inputOf(16, list, odd)});
    }
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Input in(data, size);
    const int wanted = 1 + in.take<u16>() % iconres::kMostEdge;
    const size_t length = in.take<u16>();
    const Bytes list = in.take(length);
    const std::vector<iconres::Frame> frames = iconres::framesOf(list, wanted);
    require(frames.size() * 14 <= list.size(), "more pictures than the list has room for");
    for (size_t i = 0; i < frames.size(); ++i) {
        const iconres::Frame& f = frames[i];
        require(f.width >= 1 && f.width <= 256 && f.height >= 1 && f.height <= 256 && f.depth >= 0 && f.depth <= 32,
                "a picture of an impossible size");
        // The one that suits best comes first: nobody later is large enough and smaller than an earlier one.
        if (i)
            require(!(f.width >= wanted && (frames[i - 1].width < wanted || frames[i - 1].width > f.width)),
                    "the pictures are not in the order of how they suit");
    }
    Bytes picture = in.rest();
    if (iconres::examine(picture) == iconres::Kind::Bitmap) checkBitmap(picture);
    return 0;
}
