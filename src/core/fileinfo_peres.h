// Resources read out of a program file that is mapped as data only: nothing in the file runs, and
// nothing but the kernel is needed. The file may be damaged, or made to mislead: a resource entry can
// point anywhere and claim any size, and a mapped file can fail to page in.
#pragma once

#include "core/common.h"
#include "core/owned.h"

namespace tw {

// A program file mapped for its resources. `path` may be of any length.
class DataModule {
public:
    explicit DataModule(const std::wstring& path);
    HMODULE get() const noexcept { return h_.get(); }
    explicit operator bool() const noexcept { return static_cast<bool>(h_); }

private:
    Owned<HMODULE, FreeLibrary> h_;
};

// Copies a resource out of a mapped file. False when it is empty, absurdly large, or not wholly there.
bool copyResource(HMODULE module, HRSRC res, std::vector<u8>& out);

}   // namespace tw
