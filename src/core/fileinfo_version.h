// The version resource of a program file, as bytes: whatever the file's maker, or somebody who wants to
// confuse its reader, has put there. (core/fileinfo.cpp fetches it out of the file.)
#pragma once

#include "core/common.h"
#include "core/fileinfo.h"

namespace tw::version {

// Makes a version block safe to walk through. It is a tree of blocks inside each other, each with its
// own length and that of its value, and Windows' VerQueryValue goes by those lengths without comparing
// them with the memory there is. Here every block that claims more than the one around it has gets what
// there is, and what cannot be a block is made into one that is empty. A block whose lengths are true
// stays as it is. False: this is no version block at all, and is not to be handed on.
bool repairBlock(std::vector<u8>& block);

// What the block says, looked up through version.dll (haveDll is the caller's to ask). Repairs the
// block first. False when it is none.
bool readBlock(std::vector<u8>& block, VersionInfo& out);

}   // namespace tw::version
