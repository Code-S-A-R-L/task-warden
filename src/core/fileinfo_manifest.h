// What a package says about its logos: the parts of core/fileinfo_package.cpp that work on text and
// bytes alone, so that a test can hand them anything. The manifest, the names of the files beside it
// and the answers of its resource index were all written by whoever made the package.
#pragma once

#include "core/common.h"

namespace tw::package {

struct LogoRef {
    std::wstring value;   // as the manifest has it: see relativeLogoPath
    int nominalPx = 0;    // the size it is drawn at for a display at 100 %
};
struct Manifest {
    std::vector<LogoRef> logos;      // the more suitable for a small icon, the earlier
    std::optional<u32> background;   // 0xRRGGBB
};

// The text of a manifest file: UTF-16 of either byte order when it says so, UTF-8 otherwise.
std::wstring decodeText(const std::vector<u8>& bytes);

// What the manifest says about the application whose program is `program`; about the first one when
// that is none of them. Of what is not there the values are empty.
Manifest readManifest(std::wstring_view xml, const std::wstring& program);

// A logo's value as a path below the package's folder, with backslashes and none at the front. Empty
// when it names nothing, or leads out of the folder.
std::wstring relativeLogoPath(const std::wstring& value);

// What a picture file of a logo was drawn for.
struct LogoForm {
    int px = 0;     // edge length
    int rank = 0;   // lower is better: unplated, light unplated, plated target size, scale, unqualified
};
// Interprets the resource qualifiers in a file's name ("targetsize-32_altform-unplated"). False for
// variants that must not be picked (high contrast) or make no sense.
bool parseQualifiers(std::wstring_view qualifiers, int nominalPx, LogoForm& form);

// The way to ask the package's resource index where a logo is, for SHLoadIndirectString. Empty when
// the path (from relativeLogoPath) cannot be put into such a reference.
std::wstring indexReference(const std::wstring& packageFullName, std::wstring relative);
// The index's answer without the qualifiers in the file's name, so that the usual search for variants
// can run in that folder. Empty when the answer is not the path of a file.
std::wstring withoutQualifiers(const std::wstring& path);

}   // namespace tw::package
