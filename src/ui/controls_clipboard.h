// The clipboard, as far as this program uses it: plain text.
#pragma once

#include "core/common.h"

namespace ui {

class Window;

// Puts text on the clipboard. False: it could not be had (another program is holding it), or there
// was no memory; what was on it before may then still be there.
bool setClipboardText(HWND owner, const std::wstring& text);

// The same for a command of the user, who is told how it went: `done` ("Copied path"), or that the
// text could not be copied.
bool copyText(Window& w, const std::wstring& text, std::wstring done);

// The first line of the text on the clipboard, at most `maxChars` of it, ready for a one-line text
// box: control characters become spaces. Empty when there is none.
std::wstring clipboardLine(HWND owner, size_t maxChars);

}   // namespace ui
