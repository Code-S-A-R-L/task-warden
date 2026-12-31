// The Windows calls the test suites and measuring scripts need: a job that owns every process a
// script starts, windows, desktops, another program's console, hard links. Compiled by testlib.ps1
// (and by tools\dev\console-drive.ps1) when a script starts, with the C# 5 compiler Windows PowerShell
// brings along, so nothing newer than C# 5 is used here.
#pragma warning disable 0169, 0414, 0649   // fields only Windows fills in or reads
using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace TaskWardenTools {

static class Errors {
    // The error of the last Windows call that keeps one, with the name of what was attempted.
    internal static Win32Exception Last(string what) { return Of(Marshal.GetLastWin32Error(), what); }
    internal static Win32Exception Of(int code, string what) { return new Win32Exception(code, what + " failed: " + new Win32Exception(code).Message); }
}

// Everything a script starts is a member of one of these. Three things follow from that:
//  - Whatever a program of ours started in turn is ours too, and is ended with it, also when the two
//    restart each other: a job is ended as a whole.
//  - Nothing survives the script. Windows ends the members when the last handle to the job is
//    closed, however the script came to its end.
//  - Nobody else's process can be hit. A process is addressed through an open handle, never through
//    a number remembered from earlier: while the handle is open, Windows gives the number to nobody.
public sealed class ProcessJob : IDisposable {
    // The exit code of what is ended from here. Not a failure code: the program's crash watcher
    // takes it for what it is, somebody's choice, and starts nothing in its place.
    const uint EndedByScript = 0xFFFFFFFF;

    IntPtr job;

    // `memoryLimit`: bytes each member may allocate; 0 for no limit.
    public ProcessJob(bool endMembersOnClose, ulong memoryLimit) {
        job = CreateJobObjectW(IntPtr.Zero, null);
        if (job == IntPtr.Zero) throw Errors.Last("CreateJobObject");
        var limits = new ExtendedLimits();
        if (endMembersOnClose) limits.Basic.LimitFlags |= JobLimitKillOnClose;
        if (memoryLimit != 0) {
            limits.Basic.LimitFlags |= JobLimitProcessMemory;
            limits.ProcessMemoryLimit = (UIntPtr)memoryLimit;
        }
        if (!SetInformationJobObject(job, JobExtendedLimits, ref limits, Marshal.SizeOf(typeof(ExtendedLimits)))) {
            Win32Exception why = Errors.Last("SetInformationJobObject");
            Close();
            throw why;
        }
    }

    ~ProcessJob() { Close(); }
    public void Dispose() {
        Close();
        GC.SuppressFinalize(this);
    }
    void Close() {
        if (job != IntPtr.Zero) CloseHandle(job);
        job = IntPtr.Zero;
    }

    // Starts a program as a member. It does not run before it is one, so nothing it starts can be
    // missed. `inner` is a second job it becomes a member of (one with a memory limit), or null.
    // `environment` holds the variables that differ from this process's own; a null value removes one.
    // `outputFile` receives what a console program prints, or is empty.
    public Process Start(string program, string commandLine, string folder, int showWindow, IDictionary environment, string outputFile, ProcessJob inner) {
        var startup = new StartupInfo();
        startup.Size = Marshal.SizeOf(typeof(StartupInfo));
        startup.Flags = StartupUseShowWindow;
        startup.ShowWindow = (short)showWindow;
        var started = new ProcessInformation();
        IntPtr output = IntPtr.Zero, block = IntPtr.Zero;
        try {
            if (!string.IsNullOrEmpty(outputFile)) {
                var inheritable = new SecurityAttributes();
                inheritable.Length = Marshal.SizeOf(typeof(SecurityAttributes));
                inheritable.InheritHandle = 1;
                output = CreateFileW(outputFile, GenericWrite, ShareRead, ref inheritable, CreateAlways, AttributeNormal, IntPtr.Zero);
                if (output == InvalidHandle) {
                    output = IntPtr.Zero;
                    throw Errors.Last("CreateFile " + outputFile);
                }
                startup.Flags |= StartupUseStdHandles;
                startup.StdOutput = output;
                startup.StdError = output;
            }
            block = EnvironmentBlock(environment);
            // A console of its own, as a program started from the desktop has: it neither writes into
            // the console of the script nor sees the Ctrl+C pressed there.
            uint flags = CreateSuspended | CreateNewConsole | CreateUnicodeEnvironment | CreateDefaultErrorMode;
            if (!CreateProcessW(program, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, output != IntPtr.Zero, flags, block,
                                string.IsNullOrEmpty(folder) ? null : folder, ref startup, out started))
                throw Errors.Last("CreateProcess " + program);
        } finally {
            if (output != IntPtr.Zero) CloseHandle(output);
            if (block != IntPtr.Zero) Marshal.FreeHGlobal(block);
        }
        bool running = false;
        try {
            if (!AssignProcessToJobObject(job, started.Process)) throw Errors.Last("AssignProcessToJobObject");
            if (inner != null && !AssignProcessToJobObject(inner.job, started.Process)) throw Errors.Last("AssignProcessToJobObject (inner job)");
            Process process = Process.GetProcessById(started.ProcessId);
            GC.KeepAlive(process.Handle);   // opens the handle that keeps the number ours from here on
            if (ResumeThread(started.Thread) == uint.MaxValue) throw Errors.Last("ResumeThread");
            running = true;
            return process;
        } finally {
            if (!running) TerminateProcess(started.Process, EndedByScript);
            CloseHandle(started.Thread);
            CloseHandle(started.Process);
        }
    }

    // Takes in a process that was started some other way.
    public void Add(Process process) {
        if (AssignProcessToJobObject(job, process.Handle)) return;
        Win32Exception why = Errors.Last("AssignProcessToJobObject");
        if (!process.HasExited) throw why;
    }

    public bool Owns(Process process) {
        bool inside;
        return IsProcessInJob(process.Handle, job, out inside) && inside;
    }

    // The member with this id, held open; null when there is none (any more).
    public Process Open(int id) {
        Process process = null;
        try {
            process = Process.GetProcessById(id);
            if (Owns(process)) return process;
        } catch (ArgumentException) {            // it has gone
        } catch (InvalidOperationException) {    // it is going
        } catch (Win32Exception) {               // it lets nobody open it
        }
        if (process != null) process.Dispose();
        return null;
    }

    // The members alive now. A number from here is good for Open and for nothing else.
    public int[] ProcessIds() {
        const int room = 4096, header = 8;
        int bytes = header + room * IntPtr.Size;
        IntPtr list = Marshal.AllocHGlobal(bytes);
        try {
            if (!QueryJobProcessIds(job, JobProcessIdList, list, bytes, IntPtr.Zero)) throw Errors.Last("QueryInformationJobObject");
            var ids = new int[Marshal.ReadInt32(list, 4)];
            for (int i = 0; i < ids.Length; i++) ids[i] = (int)Marshal.ReadIntPtr(list, header + i * IntPtr.Size).ToInt64();
            return ids;
        } finally {
            Marshal.FreeHGlobal(list);
        }
    }

    // Ends every member at once and waits until they have gone. False: some are still there.
    public bool EndAll(int waitMilliseconds) {
        if (job == IntPtr.Zero) return true;
        TerminateJobObject(job, EndedByScript);
        Stopwatch clock = Stopwatch.StartNew();
        while (ProcessIds().Length > 0) {
            if (clock.ElapsedMilliseconds > waitMilliseconds) return false;
            System.Threading.Thread.Sleep(20);
        }
        return true;
    }

    // The most memory one member had allocated at any time, in bytes.
    public ulong PeakProcessMemory() {
        var limits = new ExtendedLimits();
        if (!QueryJobLimits(job, JobExtendedLimits, ref limits, Marshal.SizeOf(typeof(ExtendedLimits)), IntPtr.Zero)) throw Errors.Last("QueryInformationJobObject");
        return (ulong)limits.PeakProcessMemoryUsed;
    }

    static IntPtr EnvironmentBlock(IDictionary changes) {
        if (changes == null || changes.Count == 0) return IntPtr.Zero;
        var all = new SortedDictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (DictionaryEntry entry in Environment.GetEnvironmentVariables()) all[(string)entry.Key] = (string)entry.Value;
        foreach (DictionaryEntry change in changes) {
            string name = change.Key.ToString();
            if (change.Value == null) all.Remove(name);
            else all[name] = change.Value.ToString();
        }
        var text = new StringBuilder();
        foreach (KeyValuePair<string, string> variable in all) text.Append(variable.Key).Append('=').Append(variable.Value).Append('\0');
        text.Append('\0');
        return Marshal.StringToHGlobalUni(text.ToString());
    }

    const uint JobLimitProcessMemory = 0x100, JobLimitKillOnClose = 0x2000;
    const int JobProcessIdList = 3, JobExtendedLimits = 9;
    const uint CreateSuspended = 0x4, CreateNewConsole = 0x10, CreateUnicodeEnvironment = 0x400, CreateDefaultErrorMode = 0x04000000;
    const int StartupUseShowWindow = 0x1, StartupUseStdHandles = 0x100;
    const uint GenericWrite = 0x40000000, ShareRead = 1, CreateAlways = 2, AttributeNormal = 0x80;
    static readonly IntPtr InvalidHandle = new IntPtr(-1);

    [StructLayout(LayoutKind.Sequential)] struct SecurityAttributes {
        public int Length;
        public IntPtr Descriptor;
        public int InheritHandle;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct StartupInfo {
        public int Size;
        public string Reserved, Desktop, Title;
        public int X, Y, XSize, YSize, XCountChars, YCountChars, FillAttribute, Flags;
        public short ShowWindow, Reserved2Size;
        public IntPtr Reserved2, StdInput, StdOutput, StdError;
    }
    [StructLayout(LayoutKind.Sequential)] struct ProcessInformation {
        public IntPtr Process, Thread;
        public int ProcessId, ThreadId;
    }
    [StructLayout(LayoutKind.Sequential)] struct BasicLimits {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)] struct IoCounters {
        public ulong ReadOperations, WriteOperations, OtherOperations, ReadBytes, WrittenBytes, OtherBytes;
    }
    [StructLayout(LayoutKind.Sequential)] struct ExtendedLimits {
        public BasicLimits Basic;
        public IoCounters Io;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateJobObjectW(IntPtr security, string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetInformationJobObject(IntPtr job, int kind, ref ExtendedLimits info, int size);
    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "QueryInformationJobObject")]
    static extern bool QueryJobLimits(IntPtr job, int kind, ref ExtendedLimits info, int size, IntPtr returned);
    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "QueryInformationJobObject")]
    static extern bool QueryJobProcessIds(IntPtr job, int kind, IntPtr info, int size, IntPtr returned);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool inside);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateJobObject(IntPtr job, uint exitCode);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr process, uint exitCode);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, ref SecurityAttributes security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CreateProcessW(string program, StringBuilder commandLine, IntPtr processSecurity, IntPtr threadSecurity, bool inheritHandles, uint flags, IntPtr environment,
                                      string folder, ref StartupInfo startup, out ProcessInformation started);
}

// Windows, looked at and arranged from outside. Rectangles are arrays: left, top, right, bottom.
public static class Win {
    public const uint WM_SETTEXT = 0x000C, WM_CLOSE = 0x0010, WM_KEYDOWN = 0x0100, WM_MOUSEWHEEL = 0x020A;
    public const int VK_UP = 0x26, VK_DOWN = 0x28;
    public const int WHEEL_DELTA = 120;
    public const uint SWP_NOSIZE = 0x0001, SWP_NOMOVE = 0x0002, SWP_NOZORDER = 0x0004, SWP_NOACTIVATE = 0x0010;
    public const int SW_SHOWNOACTIVATE = 4, SW_SHOWMINNOACTIVE = 7;
    public const long WS_EX_TOPMOST = 0x8, WS_EX_TRANSPARENT = 0x20, WS_EX_TOOLWINDOW = 0x80, WS_EX_LAYERED = 0x80000, WS_EX_NOACTIVATE = 0x08000000;
    public static readonly IntPtr HWND_TOPMOST = new IntPtr(-1);

    // The pixels of the screen as they are, whatever scale its owner has set. Holds for this process
    // from the first call on; a process that already knows better keeps what it has.
    public static void UsePhysicalPixels() {
        try {
            if (SetProcessDpiAwarenessContext(PerMonitorAwareV2)) return;
        } catch (EntryPointNotFoundException) {   // before Windows 10 1703
        }
        SetProcessDPIAware();
    }

    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsHungAppWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll", EntryPoint = "PostMessageW")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    public static long ExtendedStyle(IntPtr window) { return GetWindowLongPtrW(window, GwlExStyle).ToInt64(); }
    public static bool IsTopmost(IntPtr window) { return window != IntPtr.Zero && (ExtendedStyle(window) & WS_EX_TOPMOST) != 0; }
    public static int OwnerOf(IntPtr window) {
        uint id;
        GetWindowThreadProcessId(window, out id);
        return (int)id;
    }
    public static string ClassOf(IntPtr window) {
        var text = new StringBuilder(256);
        GetClassNameW(window, text, text.Capacity);
        return text.ToString();
    }
    public static string TitleOf(IntPtr window) {
        var text = new StringBuilder(512);
        GetWindowTextW(window, text, text.Capacity);
        return text.ToString();
    }
    // Null when there is no such window.
    public static int[] Bounds(IntPtr window) {
        Rect r;
        return GetWindowRect(window, out r) ? new[] { r.Left, r.Top, r.Right, r.Bottom } : null;
    }
    // The part of the main screen that the taskbar leaves to programs.
    public static int[] WorkArea() {
        Rect r;
        if (!SystemParametersInfoW(SpiGetWorkArea, 0, out r, 0)) throw Errors.Last("SystemParametersInfo");
        return new[] { r.Left, r.Top, r.Right, r.Bottom };
    }

    // The window a program shows itself with: visible, on its own, wider than an icon. Zero: none yet.
    public static IntPtr MainWindow(int processId) {
        return First(delegate(IntPtr window) {
            Rect r;
            return OwnerOf(window) == processId && IsWindowVisible(window) && GetWindow(window, GwOwner) == IntPtr.Zero && GetWindowRect(window, out r) &&
                   (IsIconic(window) || r.Right - r.Left > 200);
        });
    }
    public static IntPtr FindTitled(int processId, string title) {
        return First(delegate(IntPtr window) { return OwnerOf(window) == processId && TitleOf(window) == title; });
    }
    // The same whoever it belongs to, if it can be seen.
    public static IntPtr FindVisibleTitled(string title) {
        return First(delegate(IntPtr window) { return IsWindowVisible(window) && TitleOf(window) == title; });
    }
    // A window of a class, seen or not: how a program that hides its window is reached.
    public static IntPtr FindOfClass(int processId, string className) {
        return First(delegate(IntPtr window) { return OwnerOf(window) == processId && ClassOf(window) == className; });
    }
    static IntPtr First(Predicate<IntPtr> wanted) {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr unused) {
            if (!wanted(window)) return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }

    // The window that is on the screen at a point (zero: none), and which process owns it (0: nobody).
    static IntPtr WindowAt(int x, int y) {
        IntPtr window = WindowFromPoint(new Point { X = x, Y = y });
        return window == IntPtr.Zero ? window : GetAncestor(window, GaRoot);
    }
    public static int OwnerAt(int x, int y) {
        IntPtr window = WindowAt(x, y);
        return window == IntPtr.Zero ? 0 : OwnerOf(window);
    }
    // What is on the screen where this program's window should show, looked at in its middle and near
    // all four corners. Empty: the window shows in all of them. Otherwise what was found in the first
    // place where it does not.
    public static string InTheWay(int processId, IntPtr window) {
        int[] r = Bounds(window);
        if (r == null) return "nothing: the window has gone";
        const int inset = 24;
        int left = r[0] + inset, top = r[1] + inset, right = r[2] - inset, bottom = r[3] - inset;
        int[][] places = {
            new[] { left, top }, new[] { right, top }, new[] { left, bottom }, new[] { right, bottom }, new[] { (left + right) / 2, (top + bottom) / 2 }
        };
        foreach (int[] place in places) {
            IntPtr there = WindowAt(place[0], place[1]);
            if (there != IntPtr.Zero && OwnerOf(there) == processId) continue;
            return Describe(there) + ", seen at " + place[0] + "," + place[1];
        }
        return "";
    }
    // Which window it is, for a message: its class, its program and its place. Not its title, which can
    // be the subject of somebody's letter, and has no business in a test's log.
    static string Describe(IntPtr window) {
        if (window == IntPtr.Zero) return "no window at all";
        int id = OwnerOf(window);
        string program = "a program that has just ended";
        try {
            using (Process owner = Process.GetProcessById(id)) program = owner.ProcessName + ".exe";
        } catch (ArgumentException) {
        } catch (InvalidOperationException) {
        }
        int[] r = Bounds(window);
        string at = r == null ? "nowhere" : r[0] + "," + r[1] + " - " + r[2] + "," + r[3];
        return "a window of class '" + ClassOf(window) + "' of " + program + " (process " + id + ") at " + at + (IsTopmost(window) ? ", topmost" : "");
    }

    // First and last pixel row of every visible child window of a class, within the client area of `parent`.
    public static List<int[]> ChildRows(IntPtr parent, string className) {
        var rows = new List<int[]>();
        var origin = new Point();
        if (!ClientToScreen(parent, ref origin)) return rows;
        EnumChildWindows(parent, delegate(IntPtr child, IntPtr unused) {
            Rect r;
            if (IsWindowVisible(child) && string.Equals(ClassOf(child), className, StringComparison.OrdinalIgnoreCase) && GetWindowRect(child, out r))
                rows.Add(new[] { r.Top - origin.Y, r.Bottom - origin.Y });
            return true;
        }, IntPtr.Zero);
        return rows;
    }
    public static IntPtr FindChild(IntPtr parent, string className) { return FindWindowExW(parent, IntPtr.Zero, className, null); }
    // Waits at most two seconds for a program that does not answer.
    public static bool SetText(IntPtr window, string text) {
        IntPtr result;
        return SendMessageTimeoutW(window, WM_SETTEXT, IntPtr.Zero, text, SmtoAbortIfHung, 2000, out result) != IntPtr.Zero;
    }

    // Brings a window of a test program to the front, as its user would by clicking it. A program in
    // the background may not do that, unless the last input came from it: a mouse movement by nothing
    // counts, and does nothing to whatever is in front. False: Windows did not allow it.
    public static bool Activate(IntPtr window) {
        var nothing = new[] { new MouseInput() };
        SendInput(1, nothing, Marshal.SizeOf(typeof(MouseInput)));
        SetForegroundWindow(window);
        return GetForegroundWindow() == window;
    }
    // A key that nothing is assigned to, pressed and let go as on the user's keyboard. It goes to the window
    // in front, which learns from it that somebody is using it, and does nothing else.
    public static void PressUnassignedKey() {
        const int unassigned = 0xE8, keyUp = 2;
        var keys = new[] { KeyInput(unassigned, 0), KeyInput(unassigned, keyUp) };
        SendInput((uint)keys.Length, keys, Marshal.SizeOf(typeof(MouseInput)));
    }
    // The same for a window of a program this test started, with one more way when that one is refused.
    // Made-up input counts for nothing while a program with more rights than this script is in front (a
    // tool that runs as administrator and shows a dialog, say); a window that is restored from minimized
    // is activated all the same. Not for windows of the user: theirs are not minimized by a test.
    public static bool ActivateOwn(IntPtr window) {
        if (Activate(window)) return true;
        // The program in front can keep the foreground to itself (LockSetForegroundWindow), and a press of
        // ALT lifts that, as Windows documents. A key that nothing is assigned to goes in between, so that
        // it is not the lone ALT that opens a menu in whatever is in front.
        const int alt = 0x12, unassigned = 0xE8, keyUp = 2;
        var keys = new[] { KeyInput(alt, 0), KeyInput(unassigned, 0), KeyInput(unassigned, keyUp), KeyInput(alt, keyUp) };
        SendInput((uint)keys.Length, keys, Marshal.SizeOf(typeof(MouseInput)));
        SetForegroundWindow(window);
        if (GetForegroundWindow() == window) return true;
        const int minimize = 6, restore = 9;
        ShowWindow(window, minimize);
        ShowWindow(window, restore);
        for (int i = 0; i < 20 && GetForegroundWindow() != window; i++) System.Threading.Thread.Sleep(25);
        return GetForegroundWindow() == window;
    }

    // Draws a window into a device context, also the parts that are covered or off the screen.
    public static bool Print(IntPtr window, IntPtr deviceContext) { return PrintWindow(window, deviceContext, PwRenderFullContent); }

    // Every visible window in front of `target` that overlaps it, front to back, one per line. The
    // walk also reaches the bands Windows keeps for windows of its own.
    public static string Over(IntPtr target) {
        Rect t;
        if (!GetWindowRect(target, out t)) return "";
        var text = new StringBuilder();
        int i = 0;
        for (IntPtr w = FindWindowExW(IntPtr.Zero, IntPtr.Zero, null, null); w != IntPtr.Zero && i < 6000; w = FindWindowExW(IntPtr.Zero, w, null, null), i++) {
            Rect r;
            if (!IsWindowVisible(w) || IsIconic(w) || !GetWindowRect(w, out r)) continue;
            int width = Math.Min(r.Right, t.Right) - Math.Max(r.Left, t.Left), height = Math.Min(r.Bottom, t.Bottom) - Math.Max(r.Top, t.Top);
            if (width <= 50 || height <= 50) continue;
            text.AppendFormat("         #{0} {1} topmost={2} band={3} size={4}x{5}{6}\n", i, ClassOf(w), IsTopmost(w), BandOf(w), r.Right - r.Left, r.Bottom - r.Top,
                              w == target ? "   <-- Task Warden" : "");
            if (w == target) break;
        }
        return text.ToString();
    }
    static uint BandOf(IntPtr window) {
        uint band = 0;
        try {
            GetWindowBand(window, out band);
        } catch (EntryPointNotFoundException) {   // not a documented function
        }
        return band;
    }
    // Position from the front among the visible windows (0 is in front of everything); -1: not found.
    public static int DepthOf(IntPtr target) {
        int depth = 0, walked = 0;
        for (IntPtr w = GetTopWindow(IntPtr.Zero); w != IntPtr.Zero && walked < 6000; w = GetWindow(w, GwNext), walked++) {
            if (w == target) return depth;
            if (IsWindowVisible(w)) depth++;
        }
        return -1;
    }
    // How many drawing objects (GDI), or windows, menus and the like (USER), a process has in use.
    public static int DrawingObjects(Process process) { return (int)GetGuiResources(process.Handle, 0); }
    public static int WindowObjects(Process process) { return (int)GetGuiResources(process.Handle, 1); }
    // Has a program taken a display for itself alone (exclusive full screen)?
    public static bool DisplayTakenExclusively() { return D3DKMTCheckExclusiveOwnership() != 0; }

    delegate bool WindowCallback(IntPtr window, IntPtr parameter);
    const int GwlExStyle = -20;
    const uint GwNext = 2, GwOwner = 4, GaRoot = 2, SpiGetWorkArea = 0x30, SmtoAbortIfHung = 2, PwRenderFullContent = 2;
    static readonly IntPtr PerMonitorAwareV2 = new IntPtr(-4);

    [StructLayout(LayoutKind.Sequential)] struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
    // An INPUT structure of the mouse kind (type 0): all zero is a movement by nothing.
    [StructLayout(LayoutKind.Sequential)] struct MouseData {
        public int X, Y;
        public uint Data, Flags, Time;
        public IntPtr ExtraInfo;
    }
    [StructLayout(LayoutKind.Sequential)] struct MouseInput {
        public uint Type;
        public MouseData Mouse;
    }
    // A key going down or up, in the same structure: Windows reads its first fields as the key and the flags.
    static MouseInput KeyInput(int key, int flags) {
        var input = new MouseInput();
        input.Type = 1;   // (a key, not the mouse)
        input.Mouse.X = key;
        input.Mouse.Y = flags;
        return input;
    }
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] static extern bool EnumWindows(WindowCallback callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, WindowCallback callback, IntPtr parameter);
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr window, uint which);
    [DllImport("user32.dll")] static extern IntPtr GetTopWindow(IntPtr parent);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr window, ref Point point);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Rect bounds);
    [DllImport("user32.dll")] static extern IntPtr GetWindowLongPtrW(IntPtr window, int index);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string className, string title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr SendMessageTimeoutW(IntPtr window, uint message, IntPtr wParam, string lParam, uint flags, uint milliseconds, out IntPtr result);
    [DllImport("user32.dll", SetLastError = true)] static extern bool SystemParametersInfoW(uint action, uint parameter, out Rect value, uint flags);
    [DllImport("user32.dll")] static extern uint SendInput(uint count, MouseInput[] inputs, int size);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr window, IntPtr deviceContext, uint flags);
    [DllImport("user32.dll")] static extern bool GetWindowBand(IntPtr window, out uint band);
    [DllImport("user32.dll")] static extern uint GetGuiResources(IntPtr process, uint kind);
    [DllImport("gdi32.dll")] static extern byte D3DKMTCheckExclusiveOwnership();
}

// Desktops: the one the user is looking at, and the way back to it.
public static class Desktops {
    public static string Shown() {
        IntPtr desktop = OpenInputDesktop(0, false, ReadObjects);
        if (desktop == IntPtr.Zero) return "";
        try {
            var name = new StringBuilder(256);
            int needed;
            return GetUserObjectInformationW(desktop, ObjectName, name, name.Capacity * 2, out needed) ? name.ToString() : "";
        } finally {
            CloseDesktop(desktop);
        }
    }
    public static bool SwitchTo(string name) {
        IntPtr desktop = OpenDesktopW(name, 0, false, SwitchRight);
        if (desktop == IntPtr.Zero) return false;
        try {
            return SwitchDesktop(desktop);
        } finally {
            CloseDesktop(desktop);
        }
    }
    const uint ReadObjects = 0x1, SwitchRight = 0x100;
    const int ObjectName = 2;
    [DllImport("user32.dll")] static extern IntPtr OpenInputDesktop(uint flags, bool inherit, uint access);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr OpenDesktopW(string name, uint flags, bool inherit, uint access);
    [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr desktop);
    [DllImport("user32.dll")] static extern bool SwitchDesktop(IntPtr desktop);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool GetUserObjectInformationW(IntPtr item, int index, StringBuilder text, int bytes, out int needed);
}

// The console of another process: keys typed into it, and what it shows. A process has one console at
// a time, so whoever uses this gives its own up; tools\dev\console-drive.ps1 is a process for just that.
public static class ConsoleDriver {
    const int Patience = 5000;   // milliseconds for the other console to let us in
    static IntPtr input = IntPtr.Zero;

    // Windows can refuse this for a moment, above all on a busy machine: the other program has only
    // just started and has no console yet, or a console host has not caught up. So it is asked again
    // for some seconds. The error by itself does not say what is wrong: "Access is denied" can mean
    // that this process still has a console of its own, or that the other program is ending or has
    // ended (its number stays taken while somebody holds it open, as the suites do). So both are looked
    // at, and the message says which it was.
    public static void Attach(int processId) {
        Stopwatch clock = Stopwatch.StartNew();
        for (;;) {
            FreeConsole();
            if (AttachConsole((uint)processId)) break;
            int code = Marshal.GetLastWin32Error();
            if (HasEnded(processId)) throw new InvalidOperationException("Process " + processId + " has ended, and its console with it.");
            if (clock.ElapsedMilliseconds > Patience)
                throw Errors.Of(code, "AttachConsole (tried for " + Patience / 1000 + " seconds" + (HasConsole() ? "; this process did not get rid of its own console" : "") + ")");
            System.Threading.Thread.Sleep(100);
        }
        input = Open("CONIN$");
    }
    static bool HasEnded(int processId) {
        try {
            using (Process process = Process.GetProcessById(processId)) return process.HasExited;
        } catch (ArgumentException) {   // it is not among those that run
            return true;
        } catch (Win32Exception) {      // it runs, and lets nobody look
            return false;
        } catch (InvalidOperationException) {
            return true;
        }
    }
    // Is this process attached to a console? (Only then does the name lead anywhere.)
    static bool HasConsole() {
        IntPtr screen = CreateFileW("CONOUT$", GenericReadWrite, ShareReadWrite, IntPtr.Zero, OpenExisting, 0, IntPtr.Zero);
        if (screen == new IntPtr(-1)) return false;
        CloseHandle(screen);
        return true;
    }
    static IntPtr Open(string name) {
        IntPtr handle = CreateFileW(name, GenericReadWrite, ShareReadWrite, IntPtr.Zero, OpenExisting, 0, IntPtr.Zero);
        if (handle == new IntPtr(-1)) throw Errors.Last("CreateFile " + name);
        return handle;
    }

    // The window the console is shown in. (Inside another terminal: a window that is never visible.)
    public static IntPtr Window() { return GetConsoleWindow(); }

    // A key by its code, for keys that type nothing.
    public static void PressKey(int virtualKey, char character) { Send((ushort)virtualKey, character, 0); }

    // The key that has this character on it, with Shift and the like where it takes them.
    public static void PressCharacterKey(char character) {
        char upper = char.ToUpperInvariant(character);
        if (upper >= 'A' && upper <= 'Z' || upper >= '0' && upper <= '9') {   // on every keyboard, these keys' codes are the characters themselves
            Send(upper, character, 0);
            return;
        }
        short key = VkKeyScanW(character);
        if (key == -1) throw new ArgumentException("No key of the keyboard in use types '" + character + "'.");
        int with = key >> 8;
        uint held = ((with & 1) != 0 ? ShiftHeld : 0) | ((with & 2) != 0 ? ControlHeld : 0) | ((with & 4) != 0 ? AltHeld : 0);
        Send((ushort)(key & 0xFF), character, held);
    }

    // A letter's key with Shift held: the capital letter, as the keyboard sends it.
    public static void PressShiftedLetter(char letter) {
        char upper = char.ToUpperInvariant(letter);
        if (upper < 'A' || upper > 'Z') throw new ArgumentException("'" + letter + "' is not a letter from A to Z.");
        Send(upper, upper, ShiftHeld);
    }

    // The character alone, with no key: text for an input line. A program that acts on keys sees none,
    // so text that arrives where no input line is open does nothing.
    public static void TypeCharacter(char character) { Send(0, character, 0); }

    static void Send(ushort virtualKey, char character, uint held) {
        var records = new KeyRecord[2];   // down, up
        for (int i = 0; i < records.Length; i++) {
            records[i].EventType = KeyEvent;
            records[i].KeyDown = i == 0 ? 1 : 0;
            records[i].RepeatCount = 1;
            records[i].VirtualKeyCode = virtualKey;
            records[i].Character = character;
            records[i].ControlKeyState = held;
        }
        uint written;
        if (!WriteConsoleInputW(input, records, (uint)records.Length, out written) || written != records.Length) throw Errors.Last("WriteConsoleInput");
    }

    // What the window of the console shows, line by line. (Asked for anew each time: a program can put
    // a screen of its own in the place of the first one, as the rescue console does.)
    public static string Screen() {
        IntPtr output = Open("CONOUT$");
        try {
            BufferInfo info;
            if (!GetConsoleScreenBufferInfo(output, out info)) throw Errors.Last("GetConsoleScreenBufferInfo");
            int width = info.Right - info.Left + 1, height = info.Bottom - info.Top + 1;
            var text = new StringBuilder();
            var line = new char[width];
            for (int y = 0; y < height; y++) {
                var at = new Coord { X = info.Left, Y = (short)(info.Top + y) };
                uint read;
                if (!ReadConsoleOutputCharacterW(output, line, (uint)width, at, out read)) throw Errors.Last("ReadConsoleOutputCharacter");
                text.AppendLine(new string(line, 0, (int)read).TrimEnd());
            }
            return text.ToString();
        } finally {
            CloseHandle(output);
        }
    }

    const uint GenericReadWrite = 0xC0000000, ShareReadWrite = 3, OpenExisting = 3;
    const ushort KeyEvent = 1;
    const uint AltHeld = 0x2, ControlHeld = 0x8, ShiftHeld = 0x10;
    [StructLayout(LayoutKind.Sequential)] struct Coord { public short X, Y; }
    [StructLayout(LayoutKind.Sequential)] struct BufferInfo {
        public Coord Size, Cursor;
        public ushort Attributes;
        public short Left, Top, Right, Bottom;   // the part of the buffer the window shows
        public Coord LargestWindow;
    }
    // An INPUT_RECORD that holds a key. (Its character is a UTF-16 one: without the CharSet it would be
    // handed over as a single byte.)
    [StructLayout(LayoutKind.Explicit, CharSet = CharSet.Unicode)] struct KeyRecord {
        [FieldOffset(0)] public ushort EventType;
        [FieldOffset(4)] public int KeyDown;
        [FieldOffset(8)] public ushort RepeatCount;
        [FieldOffset(10)] public ushort VirtualKeyCode;
        [FieldOffset(12)] public ushort VirtualScanCode;
        [FieldOffset(14)] public char Character;
        [FieldOffset(16)] public uint ControlKeyState;
    }
    [DllImport("kernel32.dll")] static extern bool FreeConsole();
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AttachConsole(uint processId);
    [DllImport("kernel32.dll")] static extern IntPtr GetConsoleWindow();
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetConsoleScreenBufferInfo(IntPtr console, out BufferInfo info);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool ReadConsoleOutputCharacterW(IntPtr console, [Out] char[] text, uint length, Coord at, out uint read);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool WriteConsoleInputW(IntPtr console, KeyRecord[] records, uint count, out uint written);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern short VkKeyScanW(char character);
}

public static class Threads {
    // The name a program gave a thread; empty when it gave none, or the thread has ended.
    public static string NameOf(int threadId) {
        IntPtr thread = OpenThread(QueryLimitedInformation, false, (uint)threadId);
        if (thread == IntPtr.Zero) return "";
        try {
            IntPtr text;
            if (GetThreadDescription(thread, out text) < 0 || text == IntPtr.Zero) return "";
            string name = Marshal.PtrToStringUni(text);
            LocalFree(text);
            return name;
        } catch (EntryPointNotFoundException) {   // before Windows 10 1607
            return "";
        } finally {
            CloseHandle(thread);
        }
    }
    const uint QueryLimitedInformation = 0x0800;
    [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint access, bool inherit, uint threadId);
    [DllImport("kernel32.dll")] static extern int GetThreadDescription(IntPtr thread, out IntPtr text);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr memory);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
}

// Named pipes. Copies of the program find each other by them (src\app\instance.cpp).
public static class Pipes {
    const int FileNotFound = 2;
    // Has somebody made a pipe of this name? Asking neither connects to it nor waits for it to be free.
    public static bool Exists(string name) {
        return WaitNamedPipeW(@"\\.\pipe\" + name, 1) || Marshal.GetLastWin32Error() != FileNotFound;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool WaitNamedPipeW(string name, uint milliseconds);
}

// A file of the process history, for a test that needs one without recording anything.
public static class HistoryFile {
    // What a file says that knows of one process: that it started at `started` and ended a second later.
    // (The lines are those of src\core\history_format.h.)
    public static string OfOneProcess(string name, int id, DateTime started) {
        ulong start = (ulong)started.ToFileTimeUtc();
        string key = RecordKey(start, (uint)id).ToString("x");
        string[] first = { "S", key, id.ToString(), "0", start.ToString(), "0", "0", "0", "0", "medium", name, "", "", "", "" };
        string[] last = { "E", key, (start + 10000000).ToString(), "exact", "0" };
        return "V\t1\n" + string.Join("\t", first) + "\n" + string.Join("\t", last) + "\n";
    }
    // recordId() in src\core\history_record.cpp: a line whose number is not made this way is dropped.
    static ulong RecordKey(ulong start, uint id) {
        unchecked {
            ulong x = (start ^ ((ulong)id << 40)) * 0x9E3779B97F4A7C15UL;
            x ^= x >> 31;
            x *= 0xC2B2AE3D27D4EB4FUL;
            x ^= x >> 29;
            return x != 0 ? x : 1;
        }
    }
}

// Second names for a file.
public static class HardLinks {
    public static void Create(string link, string target) {
        if (!CreateHardLinkW(link, target, IntPtr.Zero)) throw Errors.Last("CreateHardLink " + link);
    }
    // How many names the file has.
    public static int Count(string path) {
        using (var file = new System.IO.FileStream(path, System.IO.FileMode.Open, System.IO.FileAccess.Read, System.IO.FileShare.ReadWrite | System.IO.FileShare.Delete)) {
            FileInformation info;
            if (!GetFileInformationByHandle(file.SafeFileHandle, out info)) throw Errors.Last("GetFileInformationByHandle " + path);
            return (int)info.Links;
        }
    }
    [StructLayout(LayoutKind.Sequential)] struct FileInformation {
        public uint Attributes;
        public System.Runtime.InteropServices.ComTypes.FILETIME Created, Accessed, Written;
        public uint Volume, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateHardLinkW(string link, string target, IntPtr security);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetFileInformationByHandle(Microsoft.Win32.SafeHandles.SafeFileHandle file, out FileInformation info);
}

}  // namespace TaskWardenTools
