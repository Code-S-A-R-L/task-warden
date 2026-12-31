#include "core/fileinfo_iconres.h"

namespace tw::iconres {

namespace {

constexpr int kLargestListedFrame = 256;   // what a 0 in an icon directory's one-byte sizes stands for
constexpr int kMostDepth = 32;

#pragma pack(push, 2)
struct GroupHeader {
    WORD reserved, type, count;
};
struct GroupEntry {
    BYTE width, height, colorCount, reserved;
    WORD planes, bitCount;
    DWORD bytesInRes;
    WORD id;
};
#pragma pack(pop)
static_assert(sizeof(GroupHeader) == 6 && sizeof(GroupEntry) == 14);

int edgeOf(BYTE listed) {
    return listed ? listed : kLargestListedFrame;
}

int depthOf(const GroupEntry& e) {
    // (Both numbers are the file's, sixteen bits each: their product does not fit an int. A depth no
    // picture has counts as none, so that the entry comes after the honest ones.)
    const u64 depth = static_cast<u64>(e.bitCount) * std::max<u32>(e.planes, 1);
    if (depth) return depth > kMostDepth ? 0 : static_cast<int>(depth);
    return e.colorCount >= 16 ? 4 : e.colorCount >= 2 ? 1 : 8;
}

// The header of a picture in bitmap form, if everything it says fits together and the picture is as
// long as that takes. `bytes`: how long that is.
bool checkBitmap(const std::vector<u8>& picture, BITMAPINFOHEADER& header, size_t& bytes) {
    if (picture.size() < sizeof(header)) return false;
    memcpy(&header, picture.data(), sizeof(header));
    // (The height counts twice: the picture, and under it the mask of what is transparent.)
    const bool form = header.biSize == sizeof(header) && header.biPlanes <= 1 && header.biCompression == BI_RGB;
    const bool size = header.biWidth > 0 && header.biWidth <= kMostEdge && header.biHeight > 1 &&
                      header.biHeight <= 2 * kMostEdge && header.biHeight % 2 == 0;
    if (!form || !size) return false;
    const u32 depth = header.biBitCount;
    if (depth != 1 && depth != 4 && depth != 8 && depth != 16 && depth != 24 && depth != 32) return false;
    const u32 mostColors = depth <= 8 ? 1u << depth : 256u;
    const u32 colors = header.biClrUsed || depth > 8 ? header.biClrUsed : mostColors;
    if (colors > mostColors) return false;

    const size_t width = static_cast<size_t>(header.biWidth), rows = static_cast<size_t>(header.biHeight) / 2;
    const auto stride = [&](size_t bits) {
        return (width * bits + 31) / 32 * 4;
    };
    const size_t picturePart = sizeof(header) + colors * sizeof(RGBQUAD) + stride(depth) * rows;
    bytes = picturePart + stride(1) * rows;
    // A picture with transparency of its own does not need the mask, and some have none or half of one.
    return picture.size() >= (depth == 32 ? picturePart : bytes);
}

}   // namespace

std::vector<Frame> framesOf(const std::vector<u8>& group, int wanted) {
    GroupHeader header{};
    if (group.size() < sizeof(header)) return {};
    memcpy(&header, group.data(), sizeof(header));
    if (header.type != 1) return {};   // (2: a cursor)
    const size_t count = std::min<size_t>(header.count, (group.size() - sizeof(header)) / sizeof(GroupEntry));
    std::vector<Frame> frames;
    frames.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        GroupEntry e;
        memcpy(&e, group.data() + sizeof(header) + i * sizeof(e), sizeof(e));
        frames.push_back({e.id, edgeOf(e.width), edgeOf(e.height), depthOf(e)});
    }
    std::stable_sort(frames.begin(), frames.end(), [wanted](const Frame& a, const Frame& b) {
        if (a.width == b.width) return a.depth > b.depth;
        const bool aEnough = a.width >= wanted, bEnough = b.width >= wanted;
        if (aEnough != bEnough) return aEnough;
        return aEnough ? a.width < b.width : a.width > b.width;
    });
    return frames;
}

Kind examine(std::vector<u8>& picture) {
    constexpr u8 kPngSignature[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (picture.size() >= sizeof(kPngSignature) && !memcmp(picture.data(), kPngSignature, sizeof(kPngSignature)))
        return Kind::Png;
    BITMAPINFOHEADER said{};
    size_t bytes = 0;
    if (!checkBitmap(picture, said, bytes)) return Kind::Bad;
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = said.biWidth;
    header.biHeight = said.biHeight;
    header.biPlanes = 1;
    header.biBitCount = said.biBitCount;
    header.biCompression = BI_RGB;
    header.biClrUsed = said.biClrUsed;
    picture.resize(bytes, 0);   // (what follows the picture goes; a mask that is not there hides nothing)
    memcpy(picture.data(), &header, sizeof(header));
    return Kind::Bitmap;
}

}   // namespace tw::iconres
