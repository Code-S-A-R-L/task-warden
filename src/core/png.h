// Minimal PNG reader/writer, so that app logos and screenshots need no imaging component.
//
// Reader: every colour type and bit depth of the standard, with a palette's transparency and the
// transparent colour of images without one. Not interlaced images, and no colour management
// (gamma, profiles). 16-bit samples are cut down to 8. The checksums of what is used are verified:
// an image that is returned is the one that was written.
// Writer: opaque 8-bit RGB.
//
// All of these return false when it could not be done, also for want of memory; none throws.
#pragma once

#include "core/common.h"
#include "core/fileinfo_pixels.h"

namespace tw {

// premultiplied BGRA, top-down. (To change its size: resizePixels and fitPixels, declared beside
// it.)
using PngImage = PixelImage;

// How large an image the reader takes on. The file decides nothing about memory: a header of a few
// bytes can claim any size. (No edge may be longer than 4096 pixels in any case.)
struct PngLimits {
    u32 maxPixels = 2048u * 2048u;
};

bool pngDecode(const u8* data, size_t size, PngImage& out, const PngLimits& limits = {});
bool pngDecodeFile(const wchar_t* path, PngImage& out, const PngLimits& limits = {});

// `pixels` are 0x00RRGGBB, `stride` (at least `w`) in pixels. Rows are stored with fixed-Huffman
// run-length compression.
bool pngEncode(const u32* pixels, int w, int h, int stride, std::vector<u8>& out);
// A file already there is replaced once the new one is complete, and otherwise left as it was.
bool pngWriteFile(const wchar_t* path, const u32* pixels, int w, int h, int stride);

}   // namespace tw
