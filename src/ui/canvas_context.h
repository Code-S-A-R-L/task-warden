// What canvases have in common: whether drawing with GDI is wanted and working, the fonts found on
// this system, the built-in font's glyphs, the pictures, and the seam for tests. The program makes one
// before anything that draws, hands it to its windows (ui::Window, ui::StripWindow), which hand it on to
// what is in them, and keeps it until the last of them has gone. There is no other way to it.
//
// Who may change the drawing mode is settled here. A canvas that cannot get what it needs from GDI
// falls back on its own and tries again later (see Canvas::loseGdi). Only the canvas a window is
// drawn with reports that, because only there text boxes, menus and layout have to follow: the
// failure of a strip on the taskbar, a screenshot or a comparison changes nothing for the window.
//
// UI thread only, apart from the questions and switches that are atomic.
#pragma once

#include <atomic>

#include "ui/canvas_builtin_text.h"
#include "ui/canvas_capabilities.h"
#include "ui/canvas_fonts.h"
#include "ui/canvas_images.h"
#include "ui/seams.h"

namespace ui {

class RenderContext {
public:
    // `seam` has to last longer than this.
    explicit RenderContext(Seam& seam = Seam::none()) : seam_(seam) {}
    RenderContext(const RenderContext&) = delete;
    RenderContext& operator=(const RenderContext&) = delete;

    // ---- safe graphics: windows are drawn without GDI fonts or bitmaps, because that was asked for or
    // because GDI fails a window. In the second case GDI is tried again after a while.
    // Asked for by the user (--safe-mode) or by crash recovery: no canvas uses GDI for drawing.
    void requestSafeGraphics(bool on);
    bool safeRequested() const { return safeRequested_.load(std::memory_order_relaxed); }
    // Windows are being drawn without GDI, for either reason.
    bool safeGraphics() const { return safeRequested() || windowsWithoutGdi(); }
    bool safeGraphicsByFailure() const { return !safeRequested() && windowsWithoutGdi(); }
    bool windowsWithoutGdi() const { return windowsWithoutGdi_.load(std::memory_order_relaxed) > 0; }
    // Changes whenever text may come out at another size than before: the mode, or the smoothing.
    // Windows lay themselves out again, canvases make their fonts again.
    u32 generation() const { return generation_.load(std::memory_order_relaxed); }
    Capabilities capabilities() const;

    void windowLostGdi();
    void windowRegainedGdi();

    const FontFamilies& families();
    BYTE smoothing();
    void systemSettingsChanged();   // Windows announced a change of settings: the smoothing is asked for again

    BuiltinGlyphs glyphs;
    ImageStore images;

    // Where a test takes part in the drawing. (Not a part of this object: it was handed one.)
    Seam& seam() const { return seam_; }

private:
    Seam& seam_;
    std::atomic<bool> safeRequested_{false};
    std::atomic<int> windowsWithoutGdi_{0};
    std::atomic<u32> generation_{1};
    FontFamilies families_;
    bool familiesKnown_ = false;
    BYTE smoothing_ = DEFAULT_QUALITY;
    bool smoothingKnown_ = false;
};

}   // namespace ui
