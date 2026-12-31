// The icon resources of a program file, as bytes: which pictures a group of them lists, and whether a
// picture is what it says it is. Checked here, before a picture gets anywhere near the part of Windows
// that decodes icons: a copy with administrator rights does this for every program that runs, whoever
// made it. (core/fileinfo_icon.cpp fetches them out of the file.)
#pragma once

#include "core/common.h"
#include "core/fileinfo_pixels.h"

namespace tw::iconres {

inline constexpr int kMostEdge = 1024;   // pixels: the largest icon that is asked for or taken

// One picture of a group, as the group describes it.
struct Frame {
    u16 id = 0;                  // of the resource with the picture
    int width = 0, height = 0;   // pixels
    int depth = 0;               // bits per pixel
};
// The pictures a group resource lists, the one that suits an icon of `wanted` pixels best first: the
// exact size when the artist drew one, otherwise the next larger, otherwise the largest; of two of the
// same size the one with more colours. Empty when it is not a group of icons.
std::vector<Frame> framesOf(const std::vector<u8>& group, int wanted);

enum class Kind : u8 {
    Bad,      // not to be handed to anybody
    Bitmap,   // a header, rows and a mask, all of them there
    Png,      // begins like a PNG file: for this program's own reader (core/png.h)
};
// Looks at a picture. One in bitmap form is checked against its own length, and its header written
// anew from what was checked, so that nothing else in it is left for anybody to go by.
Kind examine(std::vector<u8>& picture);

}   // namespace tw::iconres
