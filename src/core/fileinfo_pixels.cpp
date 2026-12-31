#include "core/fileinfo_pixels.h"

#include <cmath>

namespace tw {

namespace {

// Bytes of so many pixels in rows of `w`. (Both are edges of an image, and not negative.)
size_t bytesOf(int w, int h) {
    return static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
}
bool sound(const PixelImage& img) {
    return img.w > 0 && img.h > 0 && img.bgra.size() == bytesOf(img.w, img.h);
}

// For every pixel of the new edge: which pixels of the old one it is made of, and how much of each.
struct Axis {
    std::vector<size_t> first, count;   // per pixel of the new edge: a part of the two below
    std::vector<size_t> index;
    std::vector<float> weight;
};

Axis makeAxis(int srcN, int dstN) {
    Axis a;
    a.first.reserve(static_cast<size_t>(dstN));
    a.count.reserve(static_cast<size_t>(dstN));
    const double scale = double(srcN) / dstN;
    for (int d = 0; d < dstN; ++d) {
        a.first.push_back(a.index.size());
        if (scale >= 1.0) {
            const double lo = d * scale, hi = (d + 1) * scale;
            for (int i = int(lo); i < srcN && i < hi; ++i) {
                const double cover = std::min(hi, double(i + 1)) - std::max(lo, double(i));
                if (cover <= 0) continue;
                a.index.push_back(static_cast<size_t>(i));
                a.weight.push_back(float(cover / scale));
            }
        } else {
            const double c = (d + 0.5) * scale - 0.5;
            const int i0 = int(std::floor(c));
            const float t = float(c - i0);
            a.index.push_back(static_cast<size_t>(std::clamp(i0, 0, srcN - 1)));
            a.weight.push_back(1.0f - t);
            a.index.push_back(static_cast<size_t>(std::clamp(i0 + 1, 0, srcN - 1)));
            a.weight.push_back(t);
        }
        a.count.push_back(a.index.size() - a.first.back());
    }
    return a;
}

}   // namespace

void resizePixels(PixelImage& img, int dw, int dh) {
    if (!sound(img) || dw <= 0 || dh <= 0 || (img.w == dw && img.h == dh)) return;
    const Axis ax = makeAxis(img.w, dw), ay = makeAxis(img.h, dh);
    const size_t columns = static_cast<size_t>(dw), fromRows = static_cast<size_t>(img.h),
                 toRows = static_cast<size_t>(dh), fromStride = static_cast<size_t>(img.w) * 4;

    std::vector<float> rows(fromRows * columns * 4);   // horizontal pass
    for (size_t y = 0; y < fromRows; ++y) {
        const u8* src = img.bgra.data() + y * fromStride;
        float* dst = rows.data() + y * columns * 4;
        for (size_t x = 0; x < columns; ++x, dst += 4) {
            float acc[4] = {};
            for (size_t k = ax.first[x], e = k + ax.count[x]; k < e; ++k) {
                const u8* s = src + ax.index[k] * 4;
                for (int c = 0; c < 4; ++c)
                    acc[c] += s[c] * ax.weight[k];
            }
            for (int c = 0; c < 4; ++c)
                dst[c] = acc[c];
        }
    }
    std::vector<u8> out(bytesOf(dw, dh));   // vertical pass
    for (size_t y = 0; y < toRows; ++y) {
        u8* dst = out.data() + y * columns * 4;
        for (size_t x = 0; x < columns; ++x, dst += 4) {
            float acc[4] = {};
            for (size_t k = ay.first[y], e = k + ay.count[y]; k < e; ++k) {
                const float* s = rows.data() + (ay.index[k] * columns + x) * 4;
                for (int c = 0; c < 4; ++c)
                    acc[c] += s[c] * ay.weight[k];
            }
            const int a = std::clamp(int(acc[3] + 0.5f), 0, 255);
            for (int c = 0; c < 3; ++c)
                dst[c] = u8(std::clamp(int(acc[c] + 0.5f), 0, a));
            dst[3] = u8(a);
        }
    }
    img.w = dw;
    img.h = dh;
    img.bgra = std::move(out);
}

void fitPixels(PixelImage& img, int size) {
    if (!sound(img) || size <= 0) return;
    const u64 sw = u64(img.w), sh = u64(img.h), edge = u64(size);
    const int dw = sw >= sh ? size : std::max(1, int((sw * edge + sh / 2) / sh));
    const int dh = sh >= sw ? size : std::max(1, int((sh * edge + sw / 2) / sw));
    resizePixels(img, dw, dh);
    if (dw == size && dh == size) return;
    std::vector<u8> square(bytesOf(size, size), 0);
    const size_t x0 = static_cast<size_t>(size - dw) / 2, y0 = static_cast<size_t>(size - dh) / 2;
    const size_t stride = static_cast<size_t>(size) * 4, rowBytes = static_cast<size_t>(dw) * 4;
    for (size_t y = 0; y < static_cast<size_t>(dh); ++y)
        memcpy(&square[(y0 + y) * stride + x0 * 4], &img.bgra[y * rowBytes], rowBytes);
    img.w = img.h = size;
    img.bgra = std::move(square);
}

}   // namespace tw
