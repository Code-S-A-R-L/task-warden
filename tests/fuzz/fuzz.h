// What the fuzz targets in this folder have in common. Each fuzz_<name>.cpp hands arbitrary bytes to one
// of the program's readers of what other people have written, and says what has to be true whatever the
// bytes are. A program is made of it in two ways (see CMakeLists.txt):
//
//   with -DTW_FUZZ=ON     libFuzzer looks for inputs that reach new code, for as long as it is let run:
//                             fuzz_png -max_total_time=60 <new inputs> tests\fuzz\corpus\png
//   with the tests        the inputs known already are tried again, and simple changes of them:
//                             fuzz_png tests\fuzz\corpus\png
//
// Either way  fuzz_<name> --make-corpus <folder>  writes the inputs the target begins with (seeds()) into
// a folder, one file each. That is how tests\fuzz\corpus\<name> is made. An input that has found a defect
// is added to it by hand, under a name that says what was wrong.
#pragma once

#include "../samples.h"

#include "core/common.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

namespace fuzz {

using namespace tw;
using samples::Bytes;

struct Seed {
    std::string name;   // of its file
    Bytes bytes;
};
// Valid samples and the kinds of damage worth beginning with. Each target defines its own.
std::vector<Seed> seeds();

// Ends the program with a message: something was not as it has to be.
[[noreturn]] void fail(const char* what);
inline void require(bool ok, const char* what) {
    if (!ok) fail(what);
}

// Numbers off the front of an input, for a target that needs some beside the bytes themselves. Zeros
// when there is nothing left.
class Input {
public:
    Input(const u8* data, size_t size) : data_(data), size_(size) {}
    template <class T>
    T take() {
        T v{};
        const size_t n = std::min(sizeof(T), size_);
        if (n) memcpy(&v, data_, n);
        data_ += n;
        size_ -= n;
        return v;
    }
    Bytes take(size_t most) {
        const size_t n = std::min(most, size_);
        Bytes out(data_, data_ + n);
        data_ += n;
        size_ -= n;
        return out;
    }
    Bytes rest() { return take(size_); }
    const u8* data() const { return data_; }
    size_t size() const { return size_; }

private:
    const u8* data_;
    size_t size_;
};

// Any bytes as text of a program: half of the inputs should not be lost on what is no UTF-8.
inline std::wstring wideOf(const u8* data, size_t size) {
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (!s.empty()) memcpy(s.data(), data, s.size() * sizeof(wchar_t));
    return s;
}

}   // namespace fuzz
