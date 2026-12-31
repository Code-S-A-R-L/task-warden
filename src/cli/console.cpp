// Where tw writes to, what it finds out about the console, and how it is told to stop.
#include "cli/cli.h"

namespace tw::cli {
namespace {

// The one console this process has, and what is written to it. Global, because Windows calls
// onConsoleEvent() with nothing but a number: it has to find what to put right by itself. Nobody
// outside this file sees any of it. openOutput() sets it up before there is a second thread; after
// that `handle`, the `is...` marks, `escapes` and `modeBefore` do not change until closeOutput(),
// when nothing is written any more, and the rest is changed under the lock (as far as
// restoreConsole() can get it).
struct Output {
    std::mutex lock;           // console events arrive on a thread of their own
    HANDLE handle = nullptr;   // null: there is nowhere to write to
    bool isFile = false;       // the --out file, which is ours to close
    bool isConsole = false;
    bool escapes = false;   // ... that understands escape sequences
    DWORD modeBefore = 0;
    bool modeChanged = false;
    bool cursorHidden = false;
    bool closed = false;   // nothing more is written
    DWORD error = 0;       // why writing failed
};
Output g_out;
std::atomic<bool> g_stop{false};
std::atomic<int> g_live{0};   // LiveScopes in existence
HANDLE g_tidy = nullptr;      // an event: set while there are none

bool writeConsole(HANDLE h, std::wstring_view s) {
    constexpr size_t kPiece = 16000;   // (some versions of Windows refuse 64 KB and more in one call)
    while (!s.empty()) {
        size_t n = std::min(s.size(), kPiece);
        if (n < s.size() && IS_HIGH_SURROGATE(s[n - 1])) --n;
        DWORD written = 0;
        if (!WriteConsoleW(h, s.data(), (DWORD)n, &written, nullptr) || !written) return false;
        s.remove_prefix(written);
    }
    return true;
}

bool writeBytes(HANDLE h, std::string_view s) {
    while (!s.empty()) {
        DWORD written = 0;
        if (!WriteFile(h, s.data(), (DWORD)std::min<size_t>(s.size(), 1u << 20), &written, nullptr)) return false;
        if (!written) {
            SetLastError(ERROR_WRITE_FAULT);
            return false;
        }
        s.remove_prefix(written);
    }
    return true;
}

bool isConsoleHandle(HANDLE h) {
    DWORD mode = 0;
    return h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode);
}

void writeError(const std::wstring& line) {
    const HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    if (isConsoleHandle(h))
        writeConsole(h, line);
    else
        writeBytes(h, narrow(line));
}

BOOL WINAPI onConsoleEvent(DWORD type) {
    const bool live = g_live.load() > 0;
    g_stop = true;
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        if (live) return TRUE;   // the command sees stopping() and ends by itself
    } else if (live && g_tidy) {
        // The window is being closed, or the user signs out: Windows ends this process as soon as
        // this returns, and after five seconds in any case.
        WaitForSingleObject(g_tidy, 4500);
    }
    restoreConsole();
    return FALSE;   // Windows ends the process
}

}   // namespace

std::wstring openOutput(const std::wstring& file) {
    if (!file.empty()) {
        const HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            return L"could not write " + file + L": " + errorMessage(e);
        }
        g_out.handle = f;
        g_out.isFile = true;
    } else {
        const HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        g_out.handle = h == INVALID_HANDLE_VALUE ? nullptr : h;
        g_out.isConsole = isConsoleHandle(g_out.handle);
        if (g_out.isConsole && GetConsoleMode(g_out.handle, &g_out.modeBefore)) {
            g_out.escapes = (g_out.modeBefore & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
            // The mode belongs to the console, not to this process: restoreConsole() puts it back.
            if (!g_out.escapes)
                g_out.escapes = g_out.modeChanged =
                    SetConsoleMode(g_out.handle, g_out.modeBefore | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
        }
    }
    g_tidy = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    SetConsoleCtrlHandler(onConsoleEvent, TRUE);
    return {};
}

void restoreConsole() {
    // Not in the middle of what another thread is writing - unless that hangs, as it does while
    // text is being selected in the window.
    std::unique_lock lock(g_out.lock, std::defer_lock);
    for (int i = 0; i < 20 && !lock.try_lock(); ++i)
        Sleep(10);
    g_out.closed = true;
    if (g_out.cursorHidden) writeConsole(g_out.handle, L"\x1b[?25h");
    if (g_out.modeChanged) SetConsoleMode(g_out.handle, g_out.modeBefore);
    g_out.cursorHidden = g_out.modeChanged = false;
}

int closeOutput(Exit code) {
    restoreConsole();
    if (g_out.isFile) {
        // (What is wrong with a file on another computer may only show here.)
        if (!g_out.error && GetFileType(g_out.handle) == FILE_TYPE_DISK && !FlushFileBuffers(g_out.handle))
            g_out.error = GetLastError();
        if (!CloseHandle(g_out.handle) && !g_out.error) g_out.error = GetLastError();
        g_out.handle = nullptr;
    }
    if (!g_out.error) return (int)code;
    // A reader that has seen enough closes its end of the pipe. That is not worth a message.
    if (g_out.error != ERROR_BROKEN_PIPE && g_out.error != ERROR_NO_DATA)
        err(L"the output could not be written: " + errorMessage(g_out.error));
    return (int)(code == Exit::Ok ? Exit::Failed : code);
}

void out(std::wstring_view text) {
    if (text.empty()) return;
    std::lock_guard lock(g_out.lock);
    if (g_out.closed) return;
    if (!g_out.handle) {   // started without an output: nobody is watching, so a live view need not go on
        g_out.closed = true;
        g_stop = true;
        return;
    }
    if (g_out.isConsole ? writeConsole(g_out.handle, text) : writeBytes(g_out.handle, narrow(text))) return;
    const DWORD e = GetLastError();
    g_out.error = e ? e : ERROR_WRITE_FAULT;
    g_out.closed = true;
    g_stop = true;
}

void err(std::wstring_view message) {
    writeError(L"tw: " + safe(message) + L"\n");
}
void errLine(std::wstring_view line) {
    writeError(safe(line) + L"\n");
}

bool redrawsInPlace() {
    return g_out.escapes;
}

int consoleWidth() {
    if (!g_out.isConsole) return 0;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    return GetConsoleScreenBufferInfo(g_out.handle, &info) ? std::max(1, info.srWindow.Right - info.srWindow.Left + 1)
                                                           : 120;
}

int consoleHeight() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    return g_out.isConsole && GetConsoleScreenBufferInfo(g_out.handle, &info)
               ? info.srWindow.Bottom - info.srWindow.Top + 1
               : 40;
}

int lineLimit() {
    const int width = consoleWidth();
    return width ? std::max(1, width - 1) : 0;
}

void hideCursor() {
    if (!g_out.escapes) return;
    {
        std::lock_guard lock(g_out.lock);
        if (g_out.closed) return;   // (nobody would show it again)
        g_out.cursorHidden = true;
    }
    out(L"\x1b[?25l");
}

std::wstring bold(const std::wstring& s) {
    return g_out.escapes ? L"\x1b[1m" + s + L"\x1b[0m" : s;
}
std::wstring dim(const std::wstring& s) {
    return g_out.escapes ? L"\x1b[2m" + s + L"\x1b[0m" : s;
}

Answer ask(const std::wstring& question) {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE), errors = GetStdHandle(STD_ERROR_HANDLE);
    // With the results going to a file the question goes to the error output, which is where the
    // person at the keyboard then sees it.
    const HANDLE screen = g_out.isConsole ? g_out.handle : isConsoleHandle(errors) ? errors : nullptr;
    DWORD before = 0;
    if (!screen || !isConsoleHandle(in) || !GetConsoleMode(in, &before)) return Answer::NobodyThere;
    if (!writeConsole(screen, question)) return Answer::NobodyThere;
    SetConsoleMode(in, before | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT);
    // The whole line is read, however long: what is left in the buffer would go to the shell.
    std::wstring line;
    wchar_t buf[256];
    DWORD read = 0;
    while (ReadConsoleW(in, buf, _countof(buf), &read, nullptr) && read) {
        if (line.size() < 1024) line.append(buf, read);
        if (buf[read - 1] == L'\n') break;
    }
    SetConsoleMode(in, before);
    const std::wstring said = toLower(trim(line));
    return said == L"y" || said == L"yes" ? Answer::Yes : Answer::No;
}

LiveScope::LiveScope() {
    if (g_live.fetch_add(1) == 0 && g_tidy) ResetEvent(g_tidy);
}
LiveScope::~LiveScope() {
    if (g_live.fetch_sub(1) == 1 && g_tidy) SetEvent(g_tidy);
}

bool stopping() {
    return g_stop.load();
}

bool sleepOrStop(DWORD ms) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (!stopping()) {
        const ULONGLONG now = GetTickCount64();
        if (now >= until) return true;
        Sleep((DWORD)std::min<ULONGLONG>(until - now, 100));
    }
    return false;
}

void leaveStartFolder() {
    wchar_t system[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system, _countof(system));
    if (n && n < _countof(system)) SetCurrentDirectoryW(system);
}

}   // namespace tw::cli
