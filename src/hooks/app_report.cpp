// (The test suites read this file: tools\tests\testlib.ps1, "what the copies noticed about themselves",
// present-tests.ps1, rescue-tests.faults.ps1 and tools\dev\measure-startup.ps1 go by its wording.)
#include "hooks/test_only.h"

#include "hooks/app_report.h"

namespace app::hooks {

using namespace tw;
using FrameStats = ui::Window::FrameStats;

namespace {

std::wstring startupText() {
    std::wstring text = L"Task Warden startup timeline (milliseconds since the process was created)\r\n";
    for (auto& [name, at] : startupMarks())
        text += format(L"%8.1f  %s\r\n", at, name.c_str());
    return text + L"\r\n";
}

std::wstring framesText(const FrameStats& f) {
    const double n = f.frames ? (double)f.frames : 1.0;
    const double copiedShare = 100.0 * f.copiedShare / n;
    std::wstring text = format(L"steady-state frames: %u drawn, %.2f ms average, %.2f ms worst, %.2f ms last\r\n",
                               f.frames, f.totalMs / n, f.maxMs, f.lastMs);
    text += format(L"per frame: %.2f ms text (GDI), %.2f ms copy to the window, "
                   L"%.2f ms everything else (our own pixel work and layout)\r\n",
                   f.textMs / n, f.presentMs / n, (f.totalMs - f.textMs - f.presentMs) / n);
    const u32 copied = f.frames - std::min(f.frames, f.nothingToCopy);
    text += format(L"copied to the window: %.1f%% of its pixels per frame on average; "
                   L"%u of %u frames changed nothing and copied nothing\r\n",
                   copiedShare, f.nothingToCopy, f.frames);
    if (copied) {
        text += format(L"  frames that did copy something: %.1f%% of the window on average\r\n",
                       100.0 * f.copiedShare / copied);
    }
    if (f.movedFrames) {
        text += format(L"  in %u frames Windows moved pixels already in the window instead (a scrolled list): "
                       L"%.1f%% of the window on average, %.1f%% copied on top\r\n",
                       f.movedFrames, 100.0 * f.movedShare / f.movedFrames, copiedShare);
    }
    return text;
}

// Where the worst pair of pictures differs, in brackets.
std::wstring worstText(const Comparison& c, const wchar_t* wanted, const wchar_t* found) {
    return format(L" (worst: %u pixels inside %d,%d - %d,%d, frame %u; %s %06X, %s %06X)", c.worstPixels, c.box[0],
                  c.box[1], c.box[2], c.box[3], c.worst, wanted, c.wanted, found, c.found);
}

std::wstring quietFramesText(const FrameStats& f, const Comparison& check) {
    if (!f.quietFrames) return {};
    const u32 whole = f.frames - std::min(f.frames, f.quietFrames);
    std::wstring text = format(L"frames made in place (a list moved, nothing else changed): %u, %.2f ms average; ",
                               f.quietFrames, f.quietMs / f.quietFrames);
    text += format(L"the other %u frames were drawn whole, %.2f ms average\r\n", whole,
                   whole ? (f.totalMs - f.quietMs) / whole : 0.0);
    text += format(L"  %u of them were asked for by nobody (Windows wanted the window drawn again); ", f.quietIdle);
    text += format(L"animation timer: %u ticks, stopped %u times\r\n", f.animTicks, f.animStops);
    if (!check.compared) return text;
    text += format(L"frames made in place and then drawn whole again to compare: %u, of which %u differed",
                   check.compared, check.differed);
    if (check.differed) text += worstText(check, L"drawn whole", L"in the frame");
    return text + L"\r\n";
}

std::wstring presentText(const Comparison& check, u32 notPresented) {
    if (!check.compared) return {};
    std::wstring text =
        format(L"window read back after %u frames: %u differed from the frame", check.compared, check.differed);
    if (check.differed) text += worstText(check, L"in the frame", L"in the window");
    text += L"\r\n";
    if (notPresented) {
        text += format(L"  %u frames were drawn while the window could not take them "
                       L"(minimized, hidden, or resized meanwhile); the next frame is copied whole\r\n",
                       notPresented);
    }
    return text;
}

}   // namespace

bool writeTimingReport(const std::wstring& path, const ui::Window& win, const TestDrawing& drawing, u32 clipFaults) {
    const FrameStats& frames = win.frameStats();
    std::wstring text = startupText() + framesText(frames) + quietFramesText(frames, drawing.madeInPlace());
    text += presentText(drawing.presented(), drawing.notPresented());
    // (Drawing areas that were set and not taken back, or the reverse.)
    text += format(L"clip faults: %u\r\n", clipFaults);
    const std::string utf8 = narrow(text);
    const Handle f(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    return f && WriteFile(f.get(), utf8.data(), (DWORD)utf8.size(), &written, nullptr) && written == utf8.size();
}

}   // namespace app::hooks
