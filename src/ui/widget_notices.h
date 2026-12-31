// The two small boxes a window draws over everything else: the tooltip at the pointer and the
// message ("toast") at the bottom. Each keeps what it shows and draws itself; when to show one is
// the window's business.
#pragma once

#include "ui/canvas.h"

namespace ui {

class Tooltip {
public:
    bool showing() const { return !text_.empty(); }
    void show(std::wstring text, Point at);
    bool hide();                      // whether there was one
    bool leftBehind(Point p) const;   // the pointer has moved away from where the tooltip came up
    void paint(Canvas& c, const Rect& client) const;

private:
    std::wstring text_;
    Point at_;
};

class Toast {
public:
    bool showing() const { return !text_.empty(); }
    void show(std::wstring text, bool error, double now);
    bool expire(double now);   // whether its time was up
    void paint(Canvas& c, const Rect& client) const;

private:
    std::wstring text_;
    bool error_ = false;
    double until_ = 0;
};

}   // namespace ui
