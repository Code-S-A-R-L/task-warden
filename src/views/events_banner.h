// The strip under a page's toolbar that says what is missing without administrator rights, with a
// button that restarts the program with them.
#pragma once

#include "ui/controls.h"

namespace app {

class PageHost;   // views/page_host.h

class ElevationBanner : public ui::Widget {
public:
    static constexpr float kHeight = 52.f;

    ElevationBanner(PageHost& host, std::wstring text);

    std::wstring text;
    // something that should work does not, and rights are not what is missing: no button
    bool warning = false;

    void layout() override;
    void paint(ui::Canvas& c) override;

private:
    ui::Button* restart_ = nullptr;
};

}   // namespace app
