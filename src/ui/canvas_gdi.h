// Owners for what GDI hands out. The order in which these things have to be given back (first
// take an object out of its device context, then delete it, then the context) is written down here
// once instead of on every way out of every function.
#pragma once

#include <windows.h>

#include <memory>
#include <type_traits>
#include <utility>

namespace ui {

// A font, bitmap or brush. It must not be selected into a device context any more when it goes.
template <class H>
struct GdiDeleter {
    using pointer = H;
    void operator()(H h) const noexcept { DeleteObject(h); }
};
template <class H>
using GdiObject = std::unique_ptr<std::remove_pointer_t<H>, GdiDeleter<H>>;

struct DcDeleter {
    using pointer = HDC;
    void operator()(HDC dc) const noexcept { DeleteDC(dc); }
};
using MemoryDc = std::unique_ptr<std::remove_pointer_t<HDC>, DcDeleter>;

// The device context of a window (or of the whole screen, for nullptr), for as long as this lives.
class WindowDc {
public:
    explicit WindowDc(HWND hwnd) : hwnd_(hwnd), dc_(GetDC(hwnd)) {}
    ~WindowDc() {
        if (dc_) ReleaseDC(hwnd_, dc_);
    }
    WindowDc(const WindowDc&) = delete;
    WindowDc& operator=(const WindowDc&) = delete;
    HDC get() const { return dc_; }
    explicit operator bool() const { return dc_ != nullptr; }

private:
    HWND hwnd_;
    HDC dc_;
};

// Puts a device context back into the state it was in: clip region, selected objects, colours.
class DcState {
public:
    explicit DcState(HDC dc) : dc_(dc), saved_(SaveDC(dc)) {}
    ~DcState() {
        if (saved_) RestoreDC(dc_, saved_);
    }
    DcState(const DcState&) = delete;
    DcState& operator=(const DcState&) = delete;

private:
    HDC dc_;
    int saved_;
};

// Describes 32-bit pixels (0x00RRGGBB), first row on top.
inline BITMAPINFO topDownPixels(int w, int h) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return bi;
}

// A bitmap whose pixels both GDI and we can write, selected into a device context of its own.
class DibSurface {
public:
    DibSurface() = default;
    ~DibSurface() { reset(); }
    DibSurface(DibSurface&& o) noexcept { swap(o); }
    DibSurface& operator=(DibSurface&& o) noexcept {
        if (this != &o) {
            reset();
            swap(o);
        }
        return *this;
    }

    // False when Windows cannot provide it; what was here before is gone either way.
    bool create(int w, int h) {
        reset();
        MemoryDc dc(CreateCompatibleDC(nullptr));
        if (!dc) return false;
        const BITMAPINFO bi = topDownPixels(w, h);
        void* bits = nullptr;
        GdiObject<HBITMAP> bitmap(CreateDIBSection(dc.get(), &bi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bitmap || !bits) return false;
        const HGDIOBJ before = SelectObject(dc.get(), bitmap.get());
        if (!before) return false;
        dc_ = std::move(dc);
        bitmap_ = std::move(bitmap);
        before_ = before;
        pixels_ = static_cast<unsigned int*>(bits);
        return true;
    }
    void reset() noexcept {
        if (dc_) {
            SelectObject(dc_.get(), GetStockObject(SYSTEM_FONT));   // whatever font was in use belongs to somebody else
            SelectObject(dc_.get(), before_);
        }
        dc_.reset();
        bitmap_.reset();
        before_ = nullptr;
        pixels_ = nullptr;
    }
    HDC dc() const { return dc_.get(); }
    unsigned int* pixels() const { return pixels_; }
    explicit operator bool() const { return pixels_ != nullptr; }

private:
    void swap(DibSurface& o) noexcept {
        dc_.swap(o.dc_);
        bitmap_.swap(o.bitmap_);
        std::swap(before_, o.before_);
        std::swap(pixels_, o.pixels_);
    }

    MemoryDc dc_;
    GdiObject<HBITMAP> bitmap_;
    HGDIOBJ before_ = nullptr;   // the bitmap the context came with
    unsigned int* pixels_ = nullptr;
};

}   // namespace ui
