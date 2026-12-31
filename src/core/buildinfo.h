// Which build this is, and which build another copy of the program is.
//
// A build number belongs to sources, not to a computer. buildnumber.txt, which is committed with the
// sources, says which sources have which number, and only `build.ps1 -Number` writes it: that is how the
// builds that are handed out are made. Any other build shows itself as the number it started from, with
// a mark: "build 66 + local changes (7f53bece24e5)". The digits are the fingerprint of the sources it was
// made from, and that is what tells two builds apart. Which of two copies is the later one can be read
// from their numbers only when both numbers were given that way (compareBuilds).
#pragma once

#include "core/common.h"

namespace tw {

struct BuildId {
    u32 number = 0;         // 0: it has none. At most 65535: it is also the last part of the file version (16 bits)
    bool local = false;     // made from other sources than those the number was given to (the mark)
    bool debug = false;     // a Debug build
    std::wstring sources;   // the fingerprint of its sources; empty: the copy does not say
};

// ---------------------------------------------------------------- this copy
BuildId thisBuild();
u32 buildNumber();                     // thisBuild().number, without the mark: not for telling builds apart
const wchar_t* buildTime();            // "2026-12-30 07:40 UTC": when these sources were first built; or empty
const wchar_t* buildSources();         // as BuildId::sources
const wchar_t* buildConfiguration();   // "Release" or "Debug"
const wchar_t* buildTools();           // "MSVC 19.51.36248.0, Windows SDK 10.0.26100.0"; empty: not made by build.ps1
std::wstring buildText();              // buildText(thisBuild())
std::wstring versionText();            // "1.0.0 build 66 (2026-12-30 07:40 UTC)"

// ---------------------------------------------------------------- other copies
// "build 66", "build 66 + local changes (7f53bece24e5)" or "unnumbered build"; and ", debug" behind it
std::wstring buildText(const BuildId& id);

enum class BuildRelation : u8 {
    Same,      // the same sources, in the same configuration
    Older,     // both have a number of their own, and this is ...
    Newer,     // ... the lower one, the higher one
    Another,   // not the same, and which of the two is the later one cannot be told
};
// What `other` is, seen from `mine`.
BuildRelation compareBuilds(const BuildId& other, const BuildId& mine);
// The same against this copy, for people: "the same build", "an older build: build 64", "a newer build:
// build 70" or "another build: build 66 + local changes (7f53bece24e5)".
std::wstring buildComparedToThis(const BuildId& other);

// Which build the copy of this program in that file is, read from its version resource with nothing but
// the kernel. False when the file is missing, or is not Task Warden: product and publisher named in it
// have to be ours. (A label, not a proof: anybody can write one. What must not be fooled checks the
// signature.)
bool buildOfFile(const std::wstring& path, BuildId& id);

}   // namespace tw
