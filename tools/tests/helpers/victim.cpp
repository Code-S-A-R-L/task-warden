// Test victim for Task Warden's test suites: a program that misbehaves on request.
//   victim hang [--topmost] [--fullscreen] [--after ms]     window that stops responding
//          instead of --fullscreen: --maximized             ... an ordinary window, maximized
//                                   --oversized             ... an ordinary window larger than the screen,
//                                                               its title bar in sight
//   victim exclusive [--after ms]                           Direct3D exclusive full screen, then hangs
//   victim stubborn                                         denies everybody the right to end it
//   victim twins                                            two processes that restart each other
//   victim burn [--threads n] [--high]                      uses all the CPU it can get
//   victim tree [--depth n]                                 a chain of child processes
//   victim blink [--code n]                                 ends at once with that exit code: a process that flashes by
//   victim mother [--count n] [--code n]                    starts n blinks, a third of a second apart, and leaves
//   victim cover                                            behaves: a plain opaque window, never activated,
//                                                           for what is behind it
// Every mode takes --life <seconds> (1 to 120, default 20): the process ends itself after that long,
// whatever state it is in, so a failed test can never leave one behind. The processes it starts end
// at that same moment, not that long after their own start: the twins, too, die out.
// --tag <text> goes into the window title and is passed on; letters, digits, "-", "_" and "." only.
//
// Exit codes: 0 its time was up (or its work was done), 2 the command line was not understood,
// 3 it could not make sure of its own end and did nothing, 10 to 13 its mode could not be set up;
// blink ends with the code it was given.
//
// Built by CMakeLists.txt when a suite asks for it (Build-Helper in tools\dev\msvc-env.ps1). It shares no
// code with the product.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <sddl.h>

#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

namespace {
constexpr int kLongestLife = 120;   // seconds
// pixels an oversized window reaches over the left, right and lower edge of the screen
constexpr int kBeyond = 60;

int g_life = 20, g_after = 1500, g_threads = 0;
int g_depth = 3, g_count = 3, g_code = 0;
bool g_topmost = false, g_fullscreen = false, g_maximized = false, g_oversized = false, g_high = false;
ULONGLONG g_until = 0;   // GetTickCount64() at which this process, and all it started, ends
std::wstring g_tag = L"victim", g_mode;
std::wstring g_self;
const wchar_t* g_about = L"stops responding on purpose";   // what the window says of itself

DWORD WINAPI lifeTimer(void*) {
    for (ULONGLONG now; (now = GetTickCount64()) < g_until;)
        Sleep(static_cast<DWORD>(g_until - now));
    ExitProcess(0);
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) PostQuitMessage(0);
    if (m == WM_GETMINMAXINFO && g_oversized) {   // Windows would cut it down to the size of the screen
        auto* limits = reinterpret_cast<MINMAXINFO*>(l);
        limits->ptMaxTrackSize =
            POINT{GetSystemMetrics(SM_CXSCREEN) + 4 * kBeyond, GetSystemMetrics(SM_CYSCREEN) + 4 * kBeyond};
        return 0;
    }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(70, 8, 8));
        FillRect(dc, &r, b);
        DeleteObject(b);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 220, 220));
        const std::wstring text = L"TEST VICTIM (" + g_tag + L"): this window " + g_about +
                                  L" and closes itself within " + std::to_wstring(g_life) + L" seconds.";
        DrawTextW(dc, text.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// `activate`: comes to the front as the window its user works with. Without that it never does, not
// even when it is clicked.
HWND makeWindow(bool fullscreen, bool topmost, bool activate = true) {
    // In the display's real pixels, so that "the whole screen" is the whole screen when it is scaled.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TaskWardenTest_Victim";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    const std::wstring title = L"TaskWardenTest_Victim " + g_tag;
    RECT place{120, 120, 760, 520};
    if (fullscreen)
        place = RECT{0, 0, sw, sh};
    else if (g_oversized)
        place = RECT{-kBeyond, 0, sw + kBeyond, sh + kBeyond};
    const DWORD extended = (topmost ? WS_EX_TOPMOST : 0) | (activate ? 0 : WS_EX_NOACTIVATE);
    HWND h = CreateWindowExW(extended, wc.lpszClassName, title.c_str(), fullscreen ? WS_POPUP : WS_OVERLAPPEDWINDOW,
                             place.left, place.top, place.right - place.left, place.bottom - place.top, nullptr,
                             nullptr, wc.hInstance, nullptr);
    if (!h) return nullptr;
    // Whoever starts this program may ask for its console to stay hidden, and Windows carries that wish out on
    // the first window the program shows as well. That first time is spent here.
    ShowWindow(h, SW_HIDE);
    ShowWindow(h, !activate ? SW_SHOWNOACTIVATE : g_maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
    if (activate) SetForegroundWindow(h);
    UpdateWindow(h);
    return h;
}

void pumpFor(int ms) {
    const ULONGLONG until = GetTickCount64() + (ULONGLONG)ms;
    MSG msg;
    while (GetTickCount64() < until) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

int runHang() {
    if (!makeWindow(g_fullscreen, g_topmost)) return 12;
    pumpFor(g_after);
    for (;;)
        Sleep(1000);   // hung: the window's thread never looks at its messages again
}

// A window like any other program's. The suite that starts it puts it where it is to be.
int runCover() {
    g_about = L"is there to cover what is behind it";
    if (!makeWindow(false, false, false)) return 12;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

int runExclusive() {
    HWND h = makeWindow(true, false);
    if (!h) return 12;
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = (UINT)GetSystemMetrics(SM_CXSCREEN);   // the desktop's own mode: no resolution change
    sd.BufferDesc.Height = (UINT)GetSystemMetrics(SM_CYSCREEN);
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = h;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swap = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &swap, &dev, nullptr, &ctx);
    if (FAILED(hr)) return 10;
    hr = swap->SetFullscreenState(TRUE, nullptr);
    ID3D11Texture2D* back = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
    if (back) dev->CreateRenderTargetView(back, nullptr, &rtv);
    const ULONGLONG until = GetTickCount64() + (ULONGLONG)g_after;
    MSG msg;
    while (GetTickCount64() < until) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const float color[4] = {0.28f, 0.03f, 0.03f, 1.f};
        if (rtv) ctx->ClearRenderTargetView(rtv, color);
        swap->Present(1, 0);
    }
    // Report whether full screen was really exclusive, for the test log (stdout may be a pipe).
    BOOL fs = FALSE;
    swap->GetFullscreenState(&fs, nullptr);
    wprintf(L"exclusive setFullscreen=0x%08X state=%d\n", (unsigned)hr, fs);
    fflush(stdout);
    for (;;)
        Sleep(1000);   // hung while owning the display
}

int runStubborn() {
    // An access list that lets nobody end, suspend or even open this process for writing.
    PSECURITY_DESCRIPTOR sd = nullptr;
    // D: deny Everyone PROCESS_TERMINATE|SUSPEND_RESUME|VM_WRITE|CREATE_THREAD
    // (0x0001|0x0800|0x0020|0x0002); allow Everyone query + synchronize.
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(D;;0x0823;;;WD)(A;;0x101400;;;WD)", SDDL_REVISION_1,
                                                              &sd, nullptr))
        return 11;
    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    const DWORD rc = SetSecurityInfo(GetCurrentProcess(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                     dacl, nullptr);
    wprintf(L"stubborn dacl=%lu\n", rc);
    fflush(stdout);
    if (rc != ERROR_SUCCESS) return 13;
    for (;;)
        Sleep(1000);
}

// Starts this program again. What every one of them is told: when to end, and the tag.
HANDLE spawn(const std::wstring& args) {
    std::wstring cmd = L"\"" + g_self + L"\" " + args + L" --until " + std::to_wstring(g_until) + L" --tag " + g_tag;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_self.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                        &pi))
        return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// Two processes watching each other: whenever one dies, the other starts it again.
int runTwins(DWORD partner) {
    HANDLE other = partner ? OpenProcess(SYNCHRONIZE, FALSE, partner) : nullptr;
    for (;;) {
        if (!other) other = spawn(L"twins --partner " + std::to_wstring(GetCurrentProcessId()));
        if (!other) {
            Sleep(200);
            continue;
        }
        WaitForSingleObject(other, INFINITE);
        CloseHandle(other);
        other = nullptr;
    }
}

DWORD WINAPI burnThread(void*) {
    volatile unsigned long long x = 0;
    for (;;)
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
}

int runBurn() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const int n = g_threads > 0 ? g_threads : (int)si.dwNumberOfProcessors;
    if (g_high) SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    for (int i = 0; i < n; ++i) {
        const HANDLE thread = CreateThread(nullptr, 0, burnThread, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    for (;;)
        Sleep(1000);
}

int runTree() {
    if (g_depth > 1) spawn(L"tree --depth " + std::to_wstring(g_depth - 1));
    for (;;)
        Sleep(1000);
}

// A program that starts others and leaves: its children live for a few milliseconds each.
int runMother() {
    for (int i = 0; i < g_count; ++i) {
        if (HANDLE child = spawn(L"blink --code " + std::to_wstring(g_code))) CloseHandle(child);
        Sleep(330);
    }
    return 0;
}

// ---------------------------------------------------------------- the command line
std::wstring ownPath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size());
        if (!n || path.size() > 32768) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

bool parseNumber(const wchar_t* text, unsigned long long lowest, unsigned long long highest, unsigned long long& out) {
    if (!text || !*text || wcsspn(text, L"0123456789") != wcslen(text) || wcslen(text) > 19) return false;
    out = wcstoull(text, nullptr, 10);
    return out >= lowest && out <= highest;
}

// Tags are passed on and searched for in command lines: nothing in them that would need quoting.
bool plainTag(const std::wstring& tag) {
    return !tag.empty() && tag.size() <= 64 &&
           tag.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") ==
               std::wstring::npos;
}

// Everything that is not understood is refused: a test that misspells a switch must not go on with a
// victim that does something else.
bool parseArguments(int argc, wchar_t** argv, DWORD& partner) {
    const struct {
        const wchar_t* name;
        int* value;
        unsigned long long lowest, highest;
    } numbers[] = {{L"--life", &g_life, 1, kLongestLife}, {L"--after", &g_after, 0, 600000},
                   {L"--threads", &g_threads, 0, 1024},   {L"--depth", &g_depth, 1, 32},
                   {L"--count", &g_count, 0, 100},        {L"--code", &g_code, 0, 0x7FFFFFFF}};
    g_mode = argc > 1 ? argv[1] : L"";
    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        const wchar_t* next = i + 1 < argc ? argv[i + 1] : nullptr;
        unsigned long long v = 0;
        bool known = false, good = true;
        for (const auto& n : numbers) {
            if (a != n.name) continue;
            known = true;
            good = parseNumber(next, n.lowest, n.highest, v);
            *n.value = (int)v;
        }
        if (a == L"--until") {
            known = true;
            good = parseNumber(next, 1, GetTickCount64() + kLongestLife * 1000ull, g_until);
        } else if (a == L"--partner") {
            known = true;
            good = parseNumber(next, 1, 0xFFFFFFFF, v);
            partner = (DWORD)v;
        } else if (a == L"--tag") {
            known = true;
            g_tag = next ? next : L"";
            good = plainTag(g_tag);
        }
        if (known) {
            ++i;   // the value
        } else if (a == L"--topmost") {
            known = g_topmost = true;
        } else if (a == L"--fullscreen") {
            known = g_fullscreen = true;
        } else if (a == L"--maximized") {
            known = g_maximized = true;
        } else if (a == L"--oversized") {
            known = g_oversized = true;
        } else if (a == L"--high") {
            known = g_high = true;
        }
        if (known && good) continue;
        wprintf(known ? L"victim: \"%s\" has no value that makes sense: \"%s\"\n"
                      : L"victim: there is no switch \"%s\"\n",
                a.c_str(), next ? next : L"");
        return false;
    }
    return true;
}
}   // namespace

int wmain(int argc, wchar_t** argv) {
    DWORD partner = 0;
    if (!parseArguments(argc, argv, partner)) return 2;
    if (!g_until) g_until = GetTickCount64() + (ULONGLONG)g_life * 1000;
    if (g_mode == L"blink") return g_code;
    // First of all what ends this process. Without it there is no process.
    g_self = ownPath();
    const HANDLE timer = CreateThread(nullptr, 0, lifeTimer, nullptr, 0, nullptr);
    if (g_self.empty() || !timer) return 3;
    SetThreadPriority(timer, THREAD_PRIORITY_TIME_CRITICAL);   // (heard also when the others burn)
    CloseHandle(timer);
    if (g_mode == L"hang") return runHang();
    if (g_mode == L"exclusive") return runExclusive();
    if (g_mode == L"stubborn") return runStubborn();
    if (g_mode == L"twins") return runTwins(partner);
    if (g_mode == L"burn") return runBurn();
    if (g_mode == L"tree") return runTree();
    if (g_mode == L"mother") return runMother();
    if (g_mode == L"cover") return runCover();
    wprintf(L"usage: victim hang|exclusive|stubborn|twins|burn|tree|blink|mother|cover [--life s] ...\n");
    return 2;
}
