// An image in memory, and the one way this program changes the size of one.
#pragma once

#include "core/common.h"

namespace tw {

// Premultiplied BGRA, top-down, w * h * 4 bytes.
struct PixelImage {
    int w = 0, h = 0;
    std::vector<u8> bgra;
};

// Resizes to exactly w x h: area average when shrinking, bilinear when enlarging. An image whose
// buffer does not match its size is left alone.
void resizePixels(PixelImage& img, int w, int h);

// Fits the image into a square of size x size: its proportions are kept, it is centred, and what it
// does not cover is transparent.
void fitPixels(PixelImage& img, int size);

}   // namespace tw
