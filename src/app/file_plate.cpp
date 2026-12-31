#include "app/file_plate.h"

#include <dwmapi.h>

#include <cmath>

namespace app {

using namespace tw;

namespace {

constexpr u32 kDefaultPlate = 0x0078D4;   // Windows' own blue
constexpr u32 kBrightestPlate = 170;      // of 255: on a brighter plate a white shape cannot be made out
constexpr u8 kEmptyAlpha = 16;            // of 255: a pixel this transparent is not part of the shape
constexpr float kCornerShare = 0.2f;      // of the plate's edge: the radius of its corners

// White can be read on it.
bool darkEnough(u32 rgb) {
    return ((rgb >> 16 & 255) * 3 + (rgb >> 8 & 255) * 6 + (rgb & 255)) / 10 < kBrightestPlate;
}

u32 plateColor(const PackageLogo& logo) {
    if (logo.plateColor && darkEnough(*logo.plateColor)) return *logo.plateColor;
    // The colour of the desktop this program is shown on: Windows' settings for the user it runs as
    // are somebody else's when an administrator's password was typed in to start it.
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if (haveDll(L"dwmapi.dll") && SUCCEEDED(DwmGetColorizationColor(&argb, &opaque)) && darkEnough(argb & 0xFFFFFF))
        return argb & 0xFFFFFF;
    return kDefaultPlate;
}

// The longer edge of the box around what is visible of a square image; 0 when nothing is.
int visibleExtent(const IconPixels& img) {
    int minX = img.w, minY = img.h, maxX = -1, maxY = -1;
    for (int y = 0; y < img.h; ++y) {
        for (int x = 0; x < img.w; ++x) {
            if (img.bgra[(size_t(y) * img.w + x) * 4 + 3] < kEmptyAlpha) continue;
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
    }
    return maxX < 0 ? 0 : std::max(maxX - minX, maxY - minY) + 1;
}

}   // namespace

// The shape is inset the way the shell draws plated logos.
IconPixels onPlate(const PackageLogo& logo) {
    IconPixels img = logo.image;
    const int size = img.w;
    const int extent = visibleExtent(img);
    const int limit = std::max(1, size * 2 / 3);   // how much of the plate the shape may fill
    if (extent > limit) {
        const int inner = std::max(1, size * limit / extent);
        IconPixels shape = logo.original;
        fitPixels(shape, inner);
        if (shape.w == inner && shape.h == inner) {
            std::fill(img.bgra.begin(), img.bgra.end(), u8(0));
            const int inset = (size - inner) / 2;
            for (int y = 0; y < inner; ++y)
                memcpy(&img.bgra[(size_t(y + inset) * size + inset) * 4], &shape.bgra[size_t(y) * inner * 4],
                       size_t(inner) * 4);
        }
    }

    const u32 rgb = plateColor(logo);
    const float half = size / 2.0f, radius = size * kCornerShare;
    const float plate[3] = {float(rgb & 255), float(rgb >> 8 & 255), float(rgb >> 16 & 255)};   // B, G, R
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float dx = std::max(std::fabs(x + 0.5f - half) - (half - radius), 0.0f);
            const float dy = std::max(std::fabs(y + 0.5f - half) - (half - radius), 0.0f);
            const float coverage = std::clamp(radius + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
            u8* p = &img.bgra[(size_t(y) * size + x) * 4];
            // how much of the plate shows through the shape
            const float under = coverage * float(255 - p[3]) / 255.0f;
            for (int channel = 0; channel < 3; ++channel)
                p[channel] = u8(std::min(255.0f, p[channel] + plate[channel] * under + 0.5f));
            p[3] = u8(std::min(255.0f, p[3] + 255.0f * under + 0.5f));
        }
    }
    return img;
}

}   // namespace app
