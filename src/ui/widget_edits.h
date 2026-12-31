// What a window does for the native EDIT controls it hosts (see TextBox): the font and brush they
// are drawn with, who stands behind which control, and which of them are on screen.
#pragma once

#include <vector>

#include "ui/base.h"
#include "ui/canvas_gdi.h"

namespace ui {

using OwnedFont = GdiObject<HFONT>;
using OwnedBrush = GdiObject<HBRUSH>;

// Implemented by widgets that host a native EDIT control.
struct EditHost {
    virtual Color editTextColor() = 0;
    virtual Color editBackColor() = 0;
    virtual void editChanged() = 0;
    // After a frame: the box is in it, with its text at `textPx` (client pixels) - or it is not
    // (null: covered by a dialog, on another page, disabled) and its control must not be seen.
    virtual void placeEdit(const RECT* textPx) = 0;
    virtual ~EditHost() = default;
};

class RenderContext;

class EditSupport {
public:
    explicit EditSupport(RenderContext& graphics) : graphics_(graphics) {}

    HFONT font(float scale);       // null when Windows has none to give (asked again next time)
    int lineHeight(float scale);   // of that font, in pixels
    HBRUSH brush(Color c);         // of the last colour asked for; null when Windows has none to give
    // The scale has changed. The font so far is handed over rather than deleted: the controls use
    // it until they have been given the next one, and the caller keeps it for that long.
    OwnedFont retireFont();

    void add(HWND edit, EditHost* host);
    void remove(EditHost* host);         // its control is gone, or it is itself
    EditHost* hostOf(HWND edit) const;   // null: not one of ours

    // While a frame is drawn, the boxes in it say where their text goes; when it is finished, the
    // controls follow. Drawing itself so touches no window.
    void beginFrame() { shown_.clear(); }
    void show(EditHost* host, const RECT& textPx) { shown_.push_back(Shown{host, textPx}); }
    void endFrame();

private:
    struct Hosted {
        HWND edit;
        EditHost* host;
    };
    struct Shown {
        EditHost* host;
        RECT textPx;
    };
    RenderContext& graphics_;   // which fonts there are
    std::vector<Hosted> hosted_;
    std::vector<Shown> shown_;
    OwnedFont font_;
    int lineHeight_ = 0;   // of font_; 0: not measured yet
    OwnedBrush brush_;
    COLORREF brushColor_ = 0;
};

}   // namespace ui
