#include "ui/controls_clipboard.h"

#include "ui/controls_words.h"
#include "ui/widget.h"

namespace ui {

namespace {
// The clipboard, open for as long as this lives. Only one program at a time can have it, and
// clipboard viewers and remote desktops look at it whenever it changes: a few short waits get past
// them. The user is waiting for an answer to a key press, so they are few.
class OpenedClipboard {
public:
    explicit OpenedClipboard(HWND owner) {
        constexpr int kTries = 5;
        constexpr DWORD kWaitMs = 10;
        for (int i = 0; i < kTries && !open_; ++i) {
            if (i) Sleep(kWaitMs);
            open_ = OpenClipboard(owner) != 0;
        }
    }
    ~OpenedClipboard() {
        if (open_) CloseClipboard();
    }
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    explicit operator bool() const { return open_; }

private:
    bool open_ = false;
};
}   // namespace

bool setClipboardText(HWND owner, const std::wstring& text) {
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    const HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return false;
    bool given = false;
    if (void* p = GlobalLock(mem)) {
        memcpy(p, text.c_str(), bytes);
        GlobalUnlock(mem);
        const OpenedClipboard clipboard(owner);
        given = clipboard && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem);
    }
    if (!given) GlobalFree(mem);   // (what the clipboard took belongs to it)
    return given;
}

bool copyText(Window& w, const std::wstring& text, std::wstring done) {
    const bool ok = setClipboardText(w.hwnd(), text);
    w.toast(ok ? std::move(done) : std::wstring(words::kCopyFailed), !ok);
    return ok;
}

std::wstring clipboardLine(HWND owner, size_t maxChars) {
    std::wstring line;
    const OpenedClipboard clipboard(owner);
    if (!clipboard) return line;
    const HANDLE mem = GetClipboardData(CF_UNICODETEXT);
    if (!mem) return line;
    const auto* p = static_cast<const wchar_t*>(GlobalLock(mem));
    if (!p) return line;
    const tw::ScopeExit unlock{[mem] {
        GlobalUnlock(mem);
    }};
    // The block comes from another program: it need not end with a NUL.
    const size_t n = std::min(GlobalSize(mem) / sizeof(wchar_t), maxChars);
    for (size_t i = 0; i < n && p[i] && p[i] != L'\r' && p[i] != L'\n'; ++i)
        line.push_back(p[i] < 0x20 ? L' ' : p[i]);
    return line;
}

}   // namespace ui
