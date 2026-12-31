// Ties a window of Windows to the C++ object that owns it. The class is registered with
// ownedWindowProc<Owner> as its procedure, and the owner passes `this` as the last argument of
// CreateWindowExW: every message then arrives in
//     LRESULT Owner::windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
// The handful of messages before WM_NCCREATE, and any after releaseOwnedWindow(), get the default
// answer.
#pragma once

#include <windows.h>

#include <new>

namespace ui {

// No exception may pass through the system code that called us. Running out of memory costs the
// message it happened in; any other exception ends the program here, where crash recovery takes over.
template <class Owner>
LRESULT CALLBACK ownedWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    Owner* owner = reinterpret_cast<Owner*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!owner) return DefWindowProcW(hwnd, msg, wp, lp);
    try {
        return owner->windowProc(hwnd, msg, wp, lp);
    } catch (const std::bad_alloc&) {
        return 0;   // the owner was already dealing with it: the default answer would come on top
    }
}

// From here on the owner hears nothing of its window any more.
inline void releaseOwnedWindow(HWND hwnd) {
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
}

// Registers a class once in the life of the program. `registered` is the caller's own flag for it.
inline bool registerOwnedWindow(const wchar_t* className, WNDPROC proc, bool& registered) {
    if (registered) return true;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = className;
    registered = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    return registered;
}

}   // namespace ui
