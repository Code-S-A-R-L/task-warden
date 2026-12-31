#include "hooks/test_only.h"

#include "hooks/app_drawing.h"

#include "core/png.h"
#include "ui/canvas_context.h"
#include "ui/widget_menu.h"
#include "ui/widget_window.h"

namespace app::hooks {

using namespace tw;
using ui::Canvas;
using ui::Facility;
using ui::MenuItem;

// ================================================================ pictures compared
void Comparison::add(const u32* wantedPixels, const u32* foundPixels, int w, int h, int tolerance) {
    const auto apart = [](u32 p, u32 q) {   // in the channel where they are furthest apart
        int most = 0;
        for (int shift = 0; shift < 24; shift += 8) {
            const int one = (int)((p >> shift) & 255), other = (int)((q >> shift) & 255);
            most = std::max(most, std::abs(one - other));
        }
        return most;
    };
    constexpr u32 kColour = 0x00FFFFFF;
    u32 bad = 0, should = 0, is = 0;
    int furthest = 0, left = w, top = h, right = 0, bottom = 0;
    for (int y = 0; y < h; ++y) {
        const u32* const a = wantedPixels + (size_t)y * w;
        const u32* const b = foundPixels + (size_t)y * w;
        for (int x = 0; x < w; ++x) {
            const u32 p = a[x] & kColour, q = b[x] & kColour;
            if (p == q) continue;
            const int distance = apart(p, q);
            if (distance <= tolerance) continue;
            ++bad;
            if (distance > furthest) {
                furthest = distance;
                should = p;
                is = q;
            }
            left = std::min(left, x);
            right = std::max(right, x + 1);
            top = std::min(top, y);
            bottom = std::max(bottom, y + 1);
        }
    }
    ++compared;
    if (!bad) return;
    ++differed;
    if (bad <= worstPixels) return;
    worstPixels = bad;
    worst = compared;
    wanted = should;
    found = is;
    box[0] = left;
    box[1] = top;
    box[2] = right;
    box[3] = bottom;
}

// ================================================================ what is asked for
void TestDrawing::apply(const TestArgs& t) {
    static const std::pair<const wchar_t*, Facility> kFacilities[] = {
        {L"gdi", Facility::Gdi}, {L"edit", Facility::Edit}, {L"menu", Facility::Menu}, {L"window", Facility::Window}};
    for (const auto& [name, facility] : kFacilities)
        if (t.fails(name)) missing_ |= (u32)facility;
    scale_ = t.scale;
    verifyPresent_ = t.verifyPresent;
    verifyInPlace_ = t.verifyFrames;
    keepDifference_ = t.timing;   // (beside the report that says how many differed)
    copyWhole_ = t.copyWhole;
    noMove_ = t.noMove;
    noQuietFrames_ = t.noQuietFrames;
    constexpr int kLeast = 16, kMost = 1024;
    if (t.runWidth) checksumRun_ = std::clamp(t.runWidth, kLeast, kMost) & ~1;   // (an even number)
}

// ================================================================ frames
// Is the window, read back, the frame we believe it shows?
void TestDrawing::shown(HDC window, const u32* pixels, int w, int h) {
    ui::DibSurface seen;
    if (!seen.create(w, h) || !BitBlt(seen.dc(), 0, 0, w, h, window, 0, 0, SRCCOPY)) return;
    GdiFlush();
    presented_.add(pixels, seen.pixels(), w, h, 0);
}

// Is a frame made in place the frame that drawing everything gives?
void TestDrawing::drawnInPlace(ui::Window& window) {
    if (!verifyInPlace_) return;
    const Canvas& made = window.canvas();
    const int w = made.frameWidth(), h = made.frameHeight();
    if (!again_) {
        again_ = std::make_unique<Canvas>(Canvas::Use::Picture, window.graphics());
        again_->standInForWindow();
    }
    const bool sameSize = again_->frameWidth() == w && again_->frameHeight() == h && again_->scale() == window.scale();
    const bool fits = again_->valid() && sameSize;
    if (!fits && !again_->attachBitmap(w, h, window.scale())) return;
    window.drawInto(*again_, false);
    // Drawing the same thing at another height can round an anti-aliased edge the other way.
    constexpr int kSameColour = 2;
    if (!made.frame() || !again_->frame()) return;
    const u32 before = madeInPlace_.worstPixels;
    madeInPlace_.add(again_->frame(), made.frame(), w, h, kSameColour);
    // The pair that differs most is kept to look at: a count says that something is wrong, not what.
    if (madeInPlace_.worstPixels > before && !keepDifference_.empty()) {
        pngWriteFile((keepDifference_ + L".in-place.png").c_str(), made.frame(), w, h, w);
        pngWriteFile((keepDifference_ + L".whole.png").c_str(), again_->frame(), w, h, w);
    }
}

// ================================================================ menus
namespace {

std::wstring_view labelOf(const MenuItem& it) {
    return std::wstring_view(it.text).substr(0, it.text.find(L'\t'));
}

void listItems(const MenuItem& parent, int depth, std::wstring& out) {
    for (const MenuItem& it : parent.sub) {
        out += std::wstring((size_t)depth * 2 + 2, L' ');
        if (it.separator) {
            out += L"--------\n";
            continue;
        }
        std::wstring label = it.text;
        std::replace(label.begin(), label.end(), L'\t', L' ');
        out += (it.checked ? L"[x] " : L"") + label;
        if (!it.enabled) out += L"  (disabled)";
        if (!it.sub.empty()) out += L"  >";
        if (!it.id.empty()) out += L"  #" + it.id;
        out += L"\n";
        listItems(it, depth + 1, out);
    }
}

// Is this the item a script means? "#taskmgr.replace" is an id; "Restart to use*" matches any item
// that begins that way; anything else is the whole label.
bool isMeant(const MenuItem& it, std::wstring_view choice) {
    if (choice.starts_with(L'#')) return !it.id.empty() && it.id == choice.substr(1);
    if (choice.ends_with(L'*')) return startsWithI(labelOf(it), choice.substr(0, choice.size() - 1));
    return equalsI(labelOf(it), choice);
}

const MenuItem* findItem(const MenuItem& parent, std::wstring_view choice) {
    for (const MenuItem& it : parent.sub) {
        if (it.separator) continue;
        if (it.sub.empty()) {
            if (isMeant(it, choice)) return &it;
        } else if (const MenuItem* found = findItem(it, choice)) {
            return found;
        }
    }
    return nullptr;
}

}   // namespace

void TestDrawing::scriptMenus(std::function<void(const std::wstring&)> log) {
    scripted_ = true;
    log_ = std::move(log);
}

// The item the script asked for before, or null: it is not there, or cannot be chosen. `asked`: there was
// such a wish. Without one this is an inspection, so the items are listed.
const MenuItem* TestDrawing::choose(const MenuItem& root, bool& asked) {
    const std::wstring choice = std::exchange(nextChoice_, {});
    asked = !choice.empty();
    if (!asked) {
        std::wstring list = L"menu:\n";
        listItems(root, 0, list);
        log_(list);
        return nullptr;
    }
    const MenuItem* const it = findItem(root, choice);
    const bool usable = it && it->enabled;
    if (!usable) ++choicesMissed_;
    log_((usable ? L"menu choice: " : it ? L"menu choice DISABLED: " : L"menu choice NOT FOUND: ") + choice);
    return usable ? it : nullptr;
}

UINT TestDrawing::trackMenu(HMENU menu, UINT flags, POINT screen, HWND owner, const MenuItem& root,
                            std::span<const MenuItem* const> items) {
    if (!scripted_) return Seam::trackMenu(menu, flags, screen, owner, root, items);
    bool asked = false;
    const MenuItem* const chosen = choose(root, asked);
    const auto at = std::find(items.begin(), items.end(), chosen);
    return chosen && at != items.end() ? (UINT)(at - items.begin()) + 1 : 0;
}

bool TestDrawing::opensDrawnMenu(const MenuItem& root) {
    if (!scripted_) return true;
    bool asked = false;
    const MenuItem* const chosen = choose(root, asked);
    if (chosen) ui::fire(chosen->action);
    return !asked;   // (an inspection lets a picture see the menu the window draws)
}

// ================================================================ pictures of the window
bool savePicture(const Canvas& c, const wchar_t* path) {
    return c.frame() && pngWriteFile(path, c.frame(), c.frameWidth(), c.frameHeight(), c.frameWidth());
}

bool WindowPicture::take(ui::Window& window, const wchar_t* path) {
    RECT rc{};
    GetClientRect(window.hwnd(), &rc);
    problem_ = L"the window has no area";
    if (rc.right <= 0 || rc.bottom <= 0) return false;
    problem_ = L"there is no memory to draw it into";
    if (!canvas_) canvas_.reset(new (std::nothrow) Canvas(Canvas::Use::Picture, window.graphics()));
    if (!canvas_ || !canvas_->attachBitmap(rc.right, rc.bottom, window.scale())) return false;
    window.drawInto(*canvas_, true);
    problem_ = L"the file could not be written";
    if (path && !savePicture(*canvas_, path)) return false;
    problem_ = L"";
    return true;
}

}   // namespace app::hooks
