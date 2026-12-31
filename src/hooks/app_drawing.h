// What a test has a say in, and looks at, when the windowed program draws and shows menus.
#pragma once

#include <functional>
#include <memory>

#include "hooks/app_args.h"
#include "ui/canvas.h"
#include "ui/seams.h"

namespace app::hooks {

// Pictures compared pixel by pixel, one pair after the other. How many differed, and the worst of them.
struct Comparison {
    ui::u32 compared = 0, differed = 0;
    ui::u32 worstPixels = 0;         // how many pixels differ in the worst pair,
    int box[4] = {0, 0, 0, 0};       // where they are (left, top, right, bottom),
    ui::u32 worst = 0;               // which pair that was (1: the first)
    ui::u32 wanted = 0, found = 0;   // and one of its pixels: as it should be, and as it is

    // Two pictures of w * h pixels. Colours that are no more than `tolerance` levels apart are the same.
    void add(const ui::u32* wantedPixels, const ui::u32* foundPixels, int w, int h, int tolerance);
};

// The dialogs and menus of a scripted run are answered here, without a hand on the mouse.
class TestDrawing final : public ui::Seam {
public:
    void apply(const TestArgs& t);

    // ---- what was found out
    const Comparison& presented() const { return presented_; }       // the window read back, against its frame
    ui::u32 notPresented() const { return notPresented_; }           // frames it could not take
    const Comparison& madeInPlace() const { return madeInPlace_; }   // against the same frame drawn whole
    ui::u32 clipFaults() const { return again_ ? again_->clipFaults() : 0; }   // (see Canvas::clipFaults)

    // ---- menus. From here on none is shown: what is in it, or what became of the choice, goes to `log`.
    void scriptMenus(std::function<void(const std::wstring&)> log);
    // The item that is chosen in the next menu: "#" and its id, its text, or the beginning of that and "*".
    void chooseNext(const std::wstring& item) { nextChoice_ = item; }
    const std::wstring& nextChoice() const { return nextChoice_; }
    int choicesMissed() const { return choicesMissed_; }   // items that were not in the menu, or disabled

    // ---- ui::Seam
    bool provides(ui::Facility f) const override { return (missing_ & (ui::u32)f) == 0; }
    float scaleFor(float asked) const override { return scale_ > 0 ? scale_ : asked; }
    int checksumRun() const override { return checksumRun_; }
    bool copiesWhole() const override { return copyWhole_; }
    bool movesPixels() const override { return !noMove_; }
    bool watchesFrames() const override { return verifyPresent_; }
    void shown(HDC window, const ui::u32* pixels, int w, int h) override;
    void notShown() override { ++notPresented_; }
    bool drawsInPlace() const override { return !noQuietFrames_; }
    void drawnInPlace(ui::Window& window) override;
    UINT trackMenu(HMENU menu, UINT flags, POINT screen, HWND owner, const ui::MenuItem& root,
                   std::span<const ui::MenuItem* const> items) override;
    bool opensDrawnMenu(const ui::MenuItem& root) override;

private:
    const ui::MenuItem* choose(const ui::MenuItem& root, bool& asked);

    ui::u32 missing_ = 0;   // Facility values
    float scale_ = 0;       // 0: that of the monitor
    int checksumRun_ = 64;
    bool verifyPresent_ = false, verifyInPlace_ = false, copyWhole_ = false, noMove_ = false, noQuietFrames_ = false;

    Comparison presented_, madeInPlace_;
    ui::u32 notPresented_ = 0;
    std::unique_ptr<ui::Canvas> again_;   // what drawnInPlace draws the whole frame into
    // where the pair of frames that differ most is saved as pictures; empty: nowhere
    std::wstring keepDifference_;

    bool scripted_ = false;
    std::function<void(const std::wstring&)> log_;
    std::wstring nextChoice_;
    int choicesMissed_ = 0;
};

// Pictures of a window, drawn off screen into a buffer that is kept from the first one on, as a window on
// screen keeps its frame buffer: a run that is short of memory later has it already.
class WindowPicture {
public:
    // Draws what is in the window as a new frame. With a path: and writes it there, as a PNG file. (Without:
    // a hidden window is never asked to paint; this is what has its icons and the like loaded.) False: that
    // failed, and problem() says at which step.
    bool take(ui::Window& window, const wchar_t* path);
    const wchar_t* problem() const { return problem_; }
    ui::u32 clipFaults() const { return canvas_ ? canvas_->clipFaults() : 0; }

private:
    std::unique_ptr<ui::Canvas> canvas_;
    const wchar_t* problem_ = L"";
};
bool savePicture(const ui::Canvas& c, const wchar_t* path);   // what is in the canvas, as a PNG file

}   // namespace app::hooks
