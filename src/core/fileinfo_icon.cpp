// Icons out of program files: see core/fileinfo.h.
#include "core/fileinfo.h"

#include "core/fileinfo_files.h"
#include "core/fileinfo_iconres.h"
#include "core/fileinfo_peres.h"
#include "core/owned.h"
#include "core/png.h"

#include <shellapi.h>

namespace tw {

namespace {

constexpr int kMaxIconEdge = iconres::kMostEdge;
constexpr DWORD kIconResourceVersion = 0x00030000;   // the one format CreateIconFromResourceEx knows
constexpr int kMostFramesTried = 4;                  // of a group whose best pictures cannot be used

using GdiBitmap = Owned<HBITMAP, DeleteObject>;
using MemoryDc = Owned<HDC, DeleteDC>;
using OwnedIcon = Owned<HICON, DestroyIcon>;

bool readBitmap32(HDC dc, HBITMAP bmp, int w, int h, std::vector<u8>& px) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    px.resize(size_t(w) * h * 4);
    return GetDIBits(dc, bmp, 0, UINT(h), px.data(), &bi, DIB_RGB_COLORS) == h;
}

// HICON -> premultiplied top-down BGRA at the icon's own size. Does not take ownership of the icon.
bool iconToPixels(HICON icon, IconPixels& out) {
    ICONINFO ii{};
    if (!icon || !GetIconInfo(icon, &ii)) return false;
    const GdiBitmap color(ii.hbmColor), mask(ii.hbmMask);
    BITMAP bm{};
    if (!GetObjectW(color ? color.get() : mask.get(), sizeof(bm), &bm)) return false;
    const int w = bm.bmWidth;
    const int h = color ? bm.bmHeight : bm.bmHeight / 2;   // monochrome: AND mask stacked on the XOR mask
    if (w <= 0 || h <= 0 || w > kMaxIconEdge || h > kMaxIconEdge) return false;

    const MemoryDc dc(CreateCompatibleDC(nullptr));
    if (!dc) return false;
    const size_t count = size_t(w) * h;
    std::vector<u8> px, maskPx;
    if (color) {
        if (!readBitmap32(dc.get(), color.get(), w, h, px)) return false;
        bool hasAlpha = false;
        for (size_t i = 0; i < count && !hasAlpha; ++i)
            hasAlpha = px[i * 4 + 3] != 0;
        if (!hasAlpha) {
            // No alpha channel (icons below 32 bpp): transparency lives in the AND mask only.
            const bool haveMask = mask && readBitmap32(dc.get(), mask.get(), w, h, maskPx);
            for (size_t i = 0; i < count; ++i)
                px[i * 4 + 3] = (haveMask && maskPx[i * 4] != 0) ? 0 : 255;
        }
    } else {
        if (!mask || !readBitmap32(dc.get(), mask.get(), w, h * 2, maskPx)) return false;
        px.resize(count * 4);
        for (size_t i = 0; i < count; ++i) {
            const u8 v = maskPx[(count + i) * 4] ? 255 : 0;
            px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = v;
            px[i * 4 + 3] = maskPx[i * 4] ? 0 : 255;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        u8* p = &px[i * 4];
        const unsigned a = p[3];
        if (a == 255) continue;
        for (int c = 0; c < 3; ++c)
            p[c] = u8((p[c] * a + 127) / 255);
    }
    out.w = w;
    out.h = h;
    out.bgra = std::move(px);
    return true;
}

// One picture of a group. What it says of itself is checked first (iconres::examine): Windows' icon
// decoder gets a well-formed bitmap or nothing, and a PNG goes to this program's own reader.
bool loadFrame(HMODULE module, const iconres::Frame& frame, IconPixels& out) {
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(frame.id), RT_ICON);
    std::vector<u8> bits;
    if (!resource || !copyResource(module, resource, bits)) return false;
    switch (iconres::examine(bits)) {
        case iconres::Kind::Png:
            return pngDecode(bits.data(), bits.size(), out,
                             PngLimits{static_cast<u32>(iconres::kMostEdge * iconres::kMostEdge)});
        case iconres::Kind::Bitmap: {
            const OwnedIcon icon(CreateIconFromResourceEx(bits.data(), static_cast<DWORD>(bits.size()), TRUE,
                                                          kIconResourceVersion, frame.width, frame.height,
                                                          LR_DEFAULTCOLOR));
            return iconToPixels(icon.get(), out);
        }
        case iconres::Kind::Bad: break;
    }
    return false;
}

HRSRC iconGroupAt(HMODULE module, int position) {
    struct Find {
        int skip;
        HRSRC found;
    } find{position, nullptr};
    EnumResourceNamesW(
        module, RT_GROUP_ICON,
        [](HMODULE m, LPCWSTR type, LPWSTR name, LONG_PTR param) -> BOOL {
            Find& f = *reinterpret_cast<Find*>(param);
            if (f.skip-- > 0) return TRUE;
            f.found = FindResourceW(m, name, type);
            return FALSE;
        },
        reinterpret_cast<LONG_PTR>(&find));
    return find.found;
}

enum class IconLookup { Loaded, NoIcon, NotAnImage };

// Icon group `index` of a PE image (>= 0: position, < 0: resource id), from the frame that suits sizePx
// best. Windows' own extraction scales the nearest frame without filtering, which is ragged at the
// 20/24/40 px that 125-250 % displays ask for; here the next larger frame is area-averaged down instead.
IconLookup extractFromResources(const std::wstring& file, int index, int sizePx, IconPixels& out) {
    const DataModule module(file);
    if (!module) return IconLookup::NotAnImage;   // .ico, a 16-bit program, or no file at all

    HRSRC group = nullptr;
    if (index >= 0)
        group = iconGroupAt(module.get(), index);
    else if (index >= -0xFFFF)
        group = FindResourceW(module.get(), MAKEINTRESOURCEW(-index), RT_GROUP_ICON);
    if (!group) return IconLookup::NoIcon;

    std::vector<u8> list;
    if (!copyResource(module.get(), group, list)) return IconLookup::NoIcon;
    int tried = 0;
    for (const iconres::Frame& frame : iconres::framesOf(list, sizePx)) {
        if (++tried > kMostFramesTried) break;
        if (!loadFrame(module.get(), frame, out)) continue;
        fitPixels(out, sizePx);
        return IconLookup::Loaded;
    }
    return IconLookup::NoIcon;
}

// PrivateExtractIcons takes nothing longer than MAX_PATH in any form. A longer path is tried by its
// short name, which is there when the volume keeps those; empty when it is not.
std::wstring withinMaxPath(const std::wstring& path) {
    if (path.size() < MAX_PATH) return path;
    const std::wstring full = longPath(path);
    const DWORD need = GetShortPathNameW(full.c_str(), nullptr, 0);
    if (!need) return {};
    std::wstring brief(need, L'\0');
    const DWORD got = GetShortPathNameW(full.c_str(), brief.data(), need);
    if (!got || got >= need) return {};
    brief.resize(got);
    if (startsWithI(brief, L"\\\\?\\UNC\\"))
        brief = L"\\\\" + brief.substr(8);
    else if (startsWithI(brief, L"\\\\?\\"))
        brief.erase(0, 4);
    return brief.size() < MAX_PATH ? brief : std::wstring();
}

enum class FileOf { Anybody, Windows };

bool extractIcon(const std::wstring& file, FileOf whose, int index, int sizePx, IconPixels& out) {
    const IconLookup found = extractFromResources(file, index, sizePx, out);
    if (found != IconLookup::NotAnImage) return found == IconLookup::Loaded;

    // .ico files, 16-bit executables and whatever else Windows itself knows how to pull an icon from.
    // Not with administrator rights: that is a decoder for a dozen old formats, and what it is given
    // here is any file somebody without those rights has put somewhere. (No program that runs is
    // among them. A file of that kind is shown with the icon for programs without one.)
    if (whose != FileOf::Windows && isElevated()) return false;
    const std::wstring brief = withinMaxPath(file);
    if (brief.empty()) return false;
    HICON extracted = nullptr;
    UINT id = 0;
    const UINT n = PrivateExtractIconsW(brief.c_str(), index, sizePx, sizePx, &extracted, &id, 1, LR_DEFAULTCOLOR);
    const OwnedIcon icon(extracted);
    if (n == 0 || n == UINT_MAX || !icon || !iconToPixels(icon.get(), out)) return false;
    fitPixels(out, sizePx);
    return true;
}

// The window manager and the graphics library, which icons are made of, can be used.
bool iconsUsable(int sizePx) {
    return sizePx > 0 && sizePx <= kMaxIconEdge && haveDll(L"user32.dll") && haveDll(L"gdi32.dll");
}

bool defaultIcon(int sizePx, IconPixels& out) {
    SHSTOCKICONINFO stock{};
    stock.cbSize = sizeof(stock);
    if (haveDll(L"shell32.dll") && SUCCEEDED(SHGetStockIconInfo(SIID_APPLICATION, SHGSI_ICONLOCATION, &stock)) &&
        stock.szPath[0] && extractIcon(stock.szPath, FileOf::Windows, stock.iIcon, sizePx, out))
        return true;
    // LoadIcon hands out a shared handle that must not be destroyed; the sized copy is ours.
    const HICON shared = LoadIconW(nullptr, IDI_APPLICATION);
    if (!shared) return false;
    const OwnedIcon copy(static_cast<HICON>(CopyImage(shared, IMAGE_ICON, sizePx, sizePx, 0)));
    if (!copy || !iconToPixels(copy.get(), out)) return false;
    fitPixels(out, sizePx);
    return true;
}

}   // namespace

bool loadFileIcon(const std::wstring& path, int sizePx, IconPixels& out) {
    out = {};
    const bool ok = answerOr(false, [&] {
        return !path.empty() && iconsUsable(sizePx) && extractIcon(path, FileOf::Anybody, 0, sizePx, out);
    });
    if (!ok) out = {};
    return ok;
}

bool loadDefaultAppIcon(int sizePx, IconPixels& out) {
    out = {};
    const bool ok = answerOr(false, [&] { return iconsUsable(sizePx) && defaultIcon(sizePx, out); });
    if (!ok) out = {};
    return ok;
}

}   // namespace tw
