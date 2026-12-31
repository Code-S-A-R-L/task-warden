// The windows of another process.
#include "core/procdetail_internal.h"
#include "core/process_facts.h"

namespace tw {
namespace {
using namespace procdetail;

constexpr size_t kMaxWindowText = 512;          // captions and class names are cut there
constexpr size_t kMaxTopLevelWindows = 16384;   // ends the walk should windows change places under it for ever

WindowInfo describeWindow(HWND hwnd, u32 tid, bool topLevel) {
    WindowInfo w;
    w.hwnd = hwnd;
    w.tid = tid;
    w.topLevel = topLevel;
    w.parent = topLevel ? GetWindow(hwnd, GW_OWNER) : GetAncestor(hwnd, GA_PARENT);
    wchar_t text[kMaxWindowText];
    // Reads the caption from the window manager without sending WM_GETTEXT, so a hung target cannot block us.
    int n = InternalGetWindowText(hwnd, text, _countof(text));
    if (n > 0) w.title.assign(text, (size_t)n);
    n = GetClassNameW(hwnd, text, _countof(text));
    if (n > 0) w.className.assign(text, (size_t)n);
    w.visible = IsWindowVisible(hwnd) != 0;
    // The per-thread "Default IME" helper windows are reported hung on threads that never pump messages
    // even while the thread's real windows are not; they say nothing about the application.
    w.hung = IsHungAppWindow(hwnd) != 0 && w.className != L"IME";
    GetWindowRect(hwnd, &w.rect);
    return w;
}

// Nothing may be thrown through the window manager: the callback notes that it ran out of memory and
// ends the enumeration.
struct ChildScan {
    u32 pid = 0;
    bool includeChildren = false;
    std::vector<WindowInfo>* out = nullptr;
    bool failed = false;
};
BOOL CALLBACK visitChild(HWND hwnd, LPARAM lp) {
    auto& scan = *reinterpret_cast<ChildScan*>(lp);
    try {
        DWORD pid = 0;
        const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
        if (!tid || pid != scan.pid) return TRUE;
        if (!scan.includeChildren) {
            // Only the process's outermost windows: those embedded directly in another process's window.
            DWORD parentPid = 0;
            GetWindowThreadProcessId(GetAncestor(hwnd, GA_PARENT), &parentPid);
            if (parentPid == scan.pid) return TRUE;
        }
        scan.out->push_back(describeWindow(hwnd, tid, false));
        return TRUE;
    } catch (const std::bad_alloc&) {
        scan.failed = true;
        return FALSE;
    }
}

// The windows of the desktop the calling thread is on.
void listWindows(u32 pid, std::vector<WindowInfo>& out, bool includeChildren) {
    std::vector<HWND> roots;
    forEachTopWindow([&roots](HWND hwnd) {
        roots.push_back(hwnd);
        return true;
    });
    // That leaves out windows in the immersive z-order bands; a FindWindowEx walk reaches them.
    std::unordered_set<HWND> seen(roots.begin(), roots.end());
    HWND next = nullptr;
    for (size_t i = 0; i < kMaxTopLevelWindows; ++i) {
        next = FindWindowExW(nullptr, next, nullptr, nullptr);
        if (!next) break;
        if (seen.insert(next).second) roots.push_back(next);
    }

    ChildScan scan;
    scan.pid = pid;
    scan.includeChildren = includeChildren;
    scan.out = &out;
    for (const HWND root : roots) {
        DWORD rootPid = 0;
        const DWORD tid = GetWindowThreadProcessId(root, &rootPid);
        if (!tid) continue;
        if (rootPid == pid) {
            out.push_back(describeWindow(root, tid, true));
            if (!includeChildren) continue;
        }
        // Foreign roots are searched too: a packaged app's CoreWindow lives inside ApplicationFrameHost's frame.
        EnumChildWindows(root, visitChild, reinterpret_cast<LPARAM>(&scan));
        if (scan.failed) throw std::bad_alloc();
    }
}

// The same for the user's desktop, wherever this thread is (the rescue screen has one of its own).
bool listUserWindows(u32 pid, std::vector<WindowInfo>& out, bool includeChildren, InspectResult& r) {
    switch (onWindowDesktop([&] { listWindows(pid, out, includeChildren); })) {
        case WindowReach::Ran: return true;
        case WindowReach::NoThread:
            return fail(r, InspectFailure::OutOfMemory,
                        L"Windows cannot provide a thread to look at the user's desktop.");
        case WindowReach::NoDesktop: break;
    }
    return fail(r, InspectFailure::NotAvailable, L"The user's desktop cannot be opened from here.");
}

}   // namespace

InspectResult enumProcessWindows(const ProcRef& target, std::vector<WindowInfo>& out, bool includeChildren) {
    out.clear();
    InspectResult r = guarded([&](InspectResult& result) {
        if (!haveDll(L"user32.dll"))
            return fail(result, InspectFailure::NotAvailable,
                        L"The window manager library of Windows (user32.dll) is not available.");
        // Windows are found by process number. Held open for the duration, the number stays this
        // process's own; one that may not be opened is at least compared before the search.
        InspectResult refused;
        const Handle hold = openInspected(target, PROCESS_QUERY_LIMITED_INFORMATION, 0, refused);
        if (!hold) {
            if (refused.failure != InspectFailure::AccessDenied) {
                result = std::move(refused);
                return false;
            }
            if (target.created && facts::creationTimeFromList(target.pid) != target.created) return failExited(result);
        }
        return listUserWindows(target.pid, out, includeChildren, result);
    });
    if (!r) out.clear();
    return r;
}

}   // namespace tw
