// What the whole process goes by and is decided once, while there is one thread: whom it reports to, and
// in a test where its files are and which computer it works on (core/seams.h). That such a value does not
// change under somebody who has already acted on it is not left to a comment: SetOnce refuses, and the
// functions that set one (setElevatedReportPipe, ...) end the program when it does.
#pragma once

#include <atomic>
#include <memory>
#include <new>
#include <utility>

namespace tw {

// Starts out as T{}. It can be set once, and only as long as nobody has read it: whoever has read
// "not set" goes by that, and would be contradicted. From then on it never changes, so that any
// thread may read it at any time, without a lock and also while the program ends (what it holds is
// never destroyed). To be a variable at file scope, where it needs no code to run before main.
template <class T>
class SetOnce {
public:
    constexpr SetOnce() noexcept = default;
    SetOnce(const SetOnce&) = delete;
    SetOnce& operator=(const SetOnce&) = delete;

    // False: it was set before, or has been read, and stays what it was.
    [[nodiscard]] bool set(T value) {
        std::unique_ptr<const T> made = std::make_unique<const T>(std::move(value));
        const T* nothing = nullptr;
        if (!value_.compare_exchange_strong(nothing, made.get(), std::memory_order_acq_rel)) return false;
        made.release();
        return true;
    }

    const T& get() const noexcept {
        if (const T* const known = value_.load(std::memory_order_acquire)) return *known;
        // The first to read it, and nothing was set: that is the answer from here on.
        const T* found = nullptr;
        const T* const unset = &unsetValue();
        return value_.compare_exchange_strong(found, unset, std::memory_order_acq_rel) ? *unset : *found;
    }

private:
    static const T& unsetValue() noexcept {
        // (In memory of its own, so that it is neither asked for from a heap that may be empty nor
        // destroyed at the end.)
        alignas(T) static unsigned char room[sizeof(T)];
        static const T& value = *::new (static_cast<void*>(room)) T{};
        return value;
    }

    mutable std::atomic<const T*> value_{nullptr};
};

// The end of a program that has broken a rule it was written to keep: says which on the standard
// error output (and to a debugger), and ends the process at once with a failure code. For mistakes in
// the program itself, which must not go on on a wrong footing - with the real registry, say, where it
// was told to use a sandbox. Never for anything that comes from outside.
[[noreturn]] void endOnMisuse(const char* rule) noexcept;

}   // namespace tw
