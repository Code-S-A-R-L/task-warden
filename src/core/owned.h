// Holds a handle that is given back by some function other than CloseHandle (for those there is
// tw::Handle): a registry key, a GDI object, a module mapped as data, a cryptography handle.
#pragma once

#include <utility>

namespace tw {

template <class T, auto Release>
class Owned {
public:
    Owned() = default;
    explicit Owned(T h) noexcept : h_(h) {}
    Owned(Owned&& o) noexcept : h_(std::exchange(o.h_, T{})) {}
    Owned& operator=(Owned&& o) noexcept {
        if (this != &o) reset(std::exchange(o.h_, T{}));
        return *this;
    }
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { reset(); }

    T get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != T{}; }
    // For functions that hand the handle back through a pointer.
    T* put() noexcept {
        reset();
        return &h_;
    }
    void reset(T h = T{}) noexcept {
        if (h_ != T{} && h_ != h) Release(h_);
        h_ = h;
    }

private:
    T h_ = T{};
};

}   // namespace tw
