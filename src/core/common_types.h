// The ground the core stands on: the Windows headers, short integer names, and two small owners.
#pragma once

#include <windows.h>

#include <cstdint>
#include <utility>

namespace tw {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;

// Owns a kernel handle. "No handle" is null here, whichever of its two ways (null,
// INVALID_HANDLE_VALUE) a Windows function has of saying so. Not for the pseudo handle that
// GetCurrentProcess() returns: it has the value of INVALID_HANDLE_VALUE, needs no closing, and
// would read as "no handle".
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) noexcept : h_(real(h)) {}
    Handle(Handle&& o) noexcept : h_(o.release()) {}
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    // Closes what it holds and takes over `h`. Given the handle it already holds it does nothing.
    void reset(HANDLE h = nullptr) noexcept {
        const HANDLE old = real(h_);
        h_ = real(h);
        if (old && old != h_) CloseHandle(old);
    }
    HANDLE get() const noexcept { return real(h_); }
    HANDLE release() noexcept { return real(std::exchange(h_, nullptr)); }
    explicit operator bool() const noexcept { return get() != nullptr; }
    // For functions that hand the handle back through a pointer.
    HANDLE* put() noexcept {
        reset();
        return &h_;
    }

private:
    static HANDLE real(HANDLE h) noexcept { return h == INVALID_HANDLE_VALUE ? nullptr : h; }
    HANDLE h_ = nullptr;   // may hold INVALID_HANDLE_VALUE after put(): always read through real()
};

// Runs `f` when the scope ends, however it ends:  ScopeExit close{[&] { CloseIt(it); }};
template <class F>
class [[nodiscard]] ScopeExit {
public:
    explicit ScopeExit(F f) : f_(std::move(f)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit() { f_(); }

private:
    F f_;
};

}   // namespace tw
