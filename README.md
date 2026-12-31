# Task Warden

A fast, native task manager that brings together the process tree and inspection tools of Process
Explorer, the performance views of Task Manager and Performance Monitor, the per-resource detail of
Resource Monitor, and live file, registry and network activity tracing.

It is built to work when the rest of Windows does not. It needs only ntdll and kernel32 to start,
comes to the front over a hung full-screen program, and keeps running when system libraries are
damaged, when handles or memory run out, or after it crashes. When no window can be made at all, it
falls back to a text console that can still end programs.

For Windows 10 (version 1809 or later) and 11, 64-bit. No runtime dependencies and no third-party
libraries.

- `taskwarden.exe`: the window (own renderer, per-monitor DPI aware, dark and light themes)
- `tw.exe`: the same engine on the command line

Measured on an 8-core laptop showing ~370 processes at 1 s updates:

| | |
|---|---|
| Window on screen | about 30-35 ms after the process is created; 45-60 ms with Microsoft Defender's real-time protection on |
| Process list filled in | about 65 ms; about 100 ms with real-time protection on |
| With every core taken by high-priority work | the program's own part stays under a fifth of a second (window 16 ms after its first instruction, list after 160 ms); before that, Windows itself can keep any new program waiting for seconds (see *Known limits*) |
| Memory | 23-26 MB private (3 MB of it an emergency reserve), 36-41 MB working set; the copy that watches over it, half a megabyte |
| CPU | about 2 % of one core (0.14 % of the machine), taking one sample costs 7 ms; with real-time protection on, 3 to 4 % and 12 ms |
| Threads / modules loaded | 19 / 61 |
| Hard-linked system DLLs | 2: `ntdll`, `kernel32` |

`tools\dev\measure-startup.ps1`, `tools\dev\threads.ps1` and `tw bench` reproduce these numbers on
your machine.

## Built like the original Task Manager

The original NT Task Manager stayed usable on a sick machine because it leaned on almost nothing.
Task Warden follows the same rules:

- **The core talks to the kernel, not to components.** The process list, CPU, memory, disk and
  network figures come from direct kernel queries on one sampling thread. Nothing in that loop waits
  on a Windows service, COM, the shell or performance counters.
- **Anything that can hang runs somewhere it cannot hurt.** Service names (Service Control
  Manager), account names (LSA), GPU per-process figures (performance counters), Wi-Fi details, drive
  discovery and every shell call (tray icon, "open file location", "run") run on separate lanes. If
  one of those components is stuck, a column goes stale; the window keeps working.
- **Two hard dependencies: `ntdll` and `kernel32`.** Every other system DLL is delay-loaded and only
  mapped when the feature that needs it is first used (the Wi-Fi library is never loaded on a wired
  desktop, the device-setup library never on a machine without a battery). A library counts as
  available only if every function Task Warden uses from it resolves, so a damaged or mismatched
  copy switches its feature off instead of taking the program down. That includes `user32`, `gdi32`
  and `advapi32`: when even those cannot be loaded, the rescue console (below) comes up instead.
- **Nothing has to be found before the first instruction runs.** The program's manifest names no
  side-by-side component, so a damaged component store cannot keep it from starting. The current
  version of Windows' own text box is asked for while the program runs, at the moment one is made;
  where that fails the plain one is used.
- **Own renderer.** Shapes, graphs and icons are rasterized by Task Warden itself into a memory
  bitmap and copied to the window with plain blits; text is plain GDI. No Direct2D, DirectWrite,
  Direct3D, DXGI or imaging component - so a busy or crashed GPU cannot slow the window down, and the
  first frame needs no graphics stack to start. GPU load, memory and temperature are read straight
  from the graphics kernel.
- **Only what changed is copied to the window.** Windows copies everything drawn into a window to
  the graphics card and charges that work to `csrss.exe`, so a task manager that re-sends its whole
  window on every redraw shows up in its own GPU column under that name. Task Warden keeps a checksum
  of what the window shows (one per 64-pixel run of every pixel row, under a megabyte, no second
  frame) and copies a frame only where it differs: a moved selection is a few rows, an unchanged
  frame is nothing. Measured on a 2560x1400 window: 15.7% of the GPU's 3D engine for `csrss.exe`
  with whole-window copies while the selection moves 60 times a second, 3.2% with this.
- **A scrolled list is moved, not sent again.** A list that scrolled is mostly the pixels the window
  already has, a few rows further up. Where that is so (checked against the same checksums, column
  by column) Windows is asked to move them and only the newly uncovered rows are copied; moving
  costs the graphics card about three quarters of receiving, and empty stretches of a list are left
  alone altogether. A wheel step glides for about five to seven frames instead of fourteen, and
  steps arriving mid-glide no longer add frames of their own. Measured on the same window: turning
  the wheel 8 steps a second cost `csrss.exe` 13.2% with whole-window copies and costs 3.5% now;
  spun at 30 steps a second, 14.6% and 6.1%. *Settings > Smooth scrolling* turns the glide off: the
  list then jumps one frame per step, like the original Task Manager (1.5% and 4.8% for the same
  two cases). It also jumps by itself when the machine is short of resources or in safe graphics.
- **A frame in which only a list moved is not drawn again.** The rows already in the frame are
  shifted and only the uncovered strip, the scroll bar and the row under the pointer are drawn. A
  frame of a gliding list costs about 5.5 ms of one core at 2560x1400 instead of 14 ms.
  The drawing suite (`present-tests.ps1`) draws every such frame a second time, whole, and compares
  the two.
- **It degrades instead of failing** (see *Safe graphics* below), **takes over from a hung copy of
  itself** (start it again and the stuck instance is replaced), **runs programs without the shell**
  (`Ctrl+N` starts processes directly, so it works when Explorer is dead), and **leaves out a page
  that cannot start** rather than refusing to run.

### Safe graphics

When Windows cannot provide drawing objects - GDI or USER handles exhausted, usually by the very
process you want to end - Task Warden switches to drawing everything itself: a built-in bitmap font,
its own text input and its own menus, no GDI fonts, bitmaps, edit controls or popup menus. Fewer
niceties (one typeface, drawn symbols instead of icon-font glyphs, typing without IME), but every
page and action still works. It happens automatically, and ends automatically: Windows is asked
again after five seconds, then after twice as long each time (every two minutes at the most), and
the window goes back to ordinary drawing when the objects can be had. `taskwarden --safe-mode`
keeps it on for the whole run. If not even a window can be created, the rescue console (below)
opens instead.

The tiers, from best to last resort:

| Tier | Used when | What draws |
|---|---|---|
| Standard | Windows can supply a memory bitmap and fonts | Own renderer for shapes, GDI ClearType for text, native edit control and menus |
| Safe graphics | A GDI memory DC, bitmap or font cannot be created (or `--safe-mode`) | Own renderer, built-in font (regular and bold, with a double-size master for headings and high-DPI screens), drawn symbols, own text input and menus |
| Single fallbacks | Only the edit control, or only the popup menu, cannot be created | Standard graphics with just that part drawn by the app |
| Rescue console | No window can be created at all, the windowing libraries cannot be loaded, or the program keeps crashing | A text-mode task manager inside the same process, needing only `ntdll` and `kernel32` |

Each failure can be simulated on a healthy system, so the real fallback code runs:
`taskwarden-test --debug-fail gdi`, `edit`, `menu`, `window` (or several, comma-separated; the test
program is described under *Command line*).
`tools\dev\gallery.ps1` renders every page in every tier into `build\gallery\index.html` for a
side-by-side look.

## When it is called for, it shows up

A task manager is wanted most when something else has the screen and will not let go. Task Warden
treats being asked for (Ctrl+Shift+Esc once *Use Task Warden instead of Task Manager* is switched on
in Settings, a second start while a copy is running, or `taskwarden --summon`) as an order:

1. **It takes the foreground**, and answers each refusal by Windows with a stronger way of asking.
   For a second and a half it takes it back from a program that grabs it again. Once you have used
   its window it stops: what comes in front after that is where you went.
2. **It goes above whatever covers it**, topmost windows included, and steps back down when the
   program that made that necessary is gone. A window that has stopped responding is recognised even
   though Windows shows a "ghost" of it that belongs to the Desktop Window Manager. An ordinary
   maximized window of a program that answers is not "in the way": nothing is forced for it.
3. **It selects the program that was in the way** on the Processes page, so Delete ends it.
4. **It checks that the screen really shows it.** A hung game in exclusive full screen leaves
   Task Warden "in front" as far as Windows is concerned, and invisible: the display still shows the
   game's last frame. No question to the window manager reveals that, so Task Warden reads the screen
   back and compares it with what it drew.
5. **If it is not on screen, it opens the rescue screen**: a private desktop that shows Task Warden
   and nothing else, the way Ctrl+Alt+Del gets past anything. The program that was in the way is
   already selected there. Esc returns to the normal desktop. *Settings > Rescue screen* goes there
   directly. So does Ctrl+Shift+Esc a second time within eight seconds, if you have not used the
   window in between and it is still not in front, or what was in the way filled the screen or had
   stopped responding. (Not knowing whether the window can be seen is not enough for this step:
   it takes a screen that cannot be read back, or a program that owns the display.)

The copy on the rescue screen is watched by the copy that stayed behind: if it exits, crashes or
stops responding, the user is taken back to their desktop.

A running copy is reached through named pipes rather than window messages, so asking for it takes
about 40 ms and tells a live copy from a hung one. A hung copy is replaced. Only a copy of the same
program file counts as "the running copy": one started from another folder, or of another build,
opens beside it and says so, rather than trust a program it cannot tell from an impostor.

## When Windows itself is in trouble

- **Crash recovery ladder.** A crash anywhere (access violation, stack overflow, uncaught exception,
  on any thread) restarts Task Warden one rung down: essentials only (no optional system component is
  touched), then essentials drawn without GDI objects, then the rescue console. Two things see to
  it. Inside the process, handlers and a thread kept ready for the purpose note what happened and
  where. Outside it, a second, sleeping copy of the program (`taskwarden --watch`, half a megabyte
  in memory) holds a handle to the first and starts the next one when the first ends with a failure
  code it did not announce: that covers the failures no code inside a process gets to see, such as
  a corrupted heap or a failed control-flow check. The next copy says in a line what the last one
  died of; `%APPDATA%\Task Warden\last-crash.txt` has that line and, under it, the places in the
  program that had called what failed and, for an exception nobody caught, what was thrown.
- **Rescue console.** `tw rescue-console`, and what the windowed program turns into when no window
  can be had. It is written against `ntdll` and `kernel32` only and takes all its memory when the
  program starts, so that it needs none when it is called: select with the arrow keys, K ends a
  process, T ends it with everything it started, S suspends or resumes, F filters, R starts a
  program, Q quits. C, M, P and N sort by CPU, memory, process id and name; with Shift the other
  way round. The heading of the column shows which way with `v` or `^`, and the list is shown
  from its top. Processes Windows cannot run without are refused, and so is anything Windows
  will not say that about.
- **Priority.** The whole process runs at High priority, like the original Task Manager, with the
  window and sampling threads above everything that is not real-time. Not only the visible threads:
  a background thread starved while holding a process-wide lock stalls the window thread behind it.
  That place is for a program that sleeps nearly all the time, so Task Warden watches itself: when
  one of its threads takes a whole processor and has stopped reporting, or all of them together
  take more than their share for several seconds, the process steps back to where ordinary
  programs run, says so in the status bar, and takes its place again by itself (at once when it is
  called for). It goes by what its own threads do, never by how busy the machine is.
- **Memory.** The core of the program is kept in physical memory (a 16 MB working-set floor); 3 MB
  is held back and released when an allocation fails; every thread has the stack it uses in
  ordinary work, and what the C++ runtime needs to report "out of memory", from its start, because
  neither can be had once memory is gone (a thread that cannot have it waits for memory rather than
  run without); and every loop survives running out (a sample or a frame is skipped, not the
  program). What the program holds without using it goes back to Windows while
  memory is short. With its window it shows every page inside a limit of 32 MB (it uses about 28);
  given less than that it stays up, says that Windows is out of memory and shows what it can.
- **Budget.** Once a second Task Warden decides how much it can afford: with memory and processor to
  spare everything runs; when memory is short, icons, signatures, Wi-Fi and battery details pause
  and event capture shrinks; when Windows has run out, capture stops and only essentials remain:
  the libraries of Windows the program can do without are left alone, as they are after a crash
  (some of them fall over when they cannot have memory themselves). The status bar says which. Event capture is capped (4 to 384 MB by budget and installed memory)
  and its name table is compacted.
- **Ending what will not be ended.** End task escalates: directly; with the debug privilege
  (administrators); by unlocking a process that denies its own user the right to end it; thread by
  thread; by asking the window manager to end the owner of its windows. Several processes are frozen
  first and then ended, so programs that restart each other get no chance to.

The rescue suite (`rescue-tests.ps1`) puts Task Warden into these situations (each optional library
damaged in turn, handle quotas really used up, memory limits, crashes, a thread of its own caught
in a loop, every core taken by high-priority work, hung full-screen windows, the rescue screen) and
checks that it copes.

## What it does

| View | Replaces | Highlights |
|---|---|---|
| **Processes** | Task Manager, Process Explorer, `ps` | Four layouts: process **tree**, **apps** (multi-process apps summed by name under Apps / Background / Windows), **users**, flat **list**. 55 columns, per-process CPU and memory sparklines, heat-mapped resource cells, new/exited process highlighting with exit codes, subtree totals on collapsed branches. |
| **Details pane** | Process Explorer properties | Overview graphs, threads (start address, state, wait reason, wait-chain / deadlock analysis), modules, handles (close handle), sockets, environment, security token + mitigations, windows. |
| **Performance** | Task Manager, Resource Monitor | CPU (overall or per logical processor, kernel time), memory with composition bar, each disk with volumes, each network adapter, each GPU (engines, memory, temperature), battery health. History up to one hour with hover read-outs. |
| **Network** | TCPView, Resource Monitor | Every TCP/UDP endpoint with owning process, state, age, reverse DNS (a name that does not lead back to its address is marked "unconfirmed"); new and closed connections highlighted; close connections. |
| **Services** | services.msc | Services and drivers, start / stop / restart / pause, startup type, jump to hosting process. Asks before a change that others depend on; services Windows cannot run without, and what they depend on, are left alone. |
| **Startup** | Task Manager, Autoruns | Run keys (also those of a policy, RunOnce and RunOnceEx), Startup folders, scheduled tasks that run at start-up or sign-in (hidden ones marked), packaged apps' startup tasks (listed, not switched); enable/disable the way Windows itself does, last BIOS time. |
| **History** | Process Monitor's process tree, Autoruns, "where did that window come from?" | Every process that started, also those that have gone: times, exit code, command line, user, integrity, signer and SHA-256, and what started it. See *Process history* below. |
| **Events** | Process Monitor | Live file, registry, network, process, image-load and disk events through kernel event tracing, with results, durations, filters and CSV export. Without administrator rights it still records process starts and exits. |
| **Counters** | Performance Monitor | Chart any Windows performance counter, up to eight at once, in own units or normalised; last/average/min/max; CSV logging; presets. |
| **Find** | Process Explorer "Find handle or DLL" | Which process has a file, key or mutex open; which process loaded a DLL; who is locking a file. |

Process actions: end task, end process tree, close gracefully, restart, suspend/resume, efficiency
mode, priority, affinity, trim working set, minidump / full dump, bring to front, go to service or
parent, open file location, file properties, search online, VirusTotal lookup by hash,
drag-to-identify window finder.

Every action is aimed at one process, known by its id *and* its start time: if that process has
gone and another has been given its id meanwhile, nothing happens to the newcomer. Something that
cannot be undone asks first, and for a process Windows depends on the question is answered with
`Ctrl+Enter`; plain `Enter` cancels there. What an elevated copy opens for you (a folder, a web
search, file properties, a program started without the administrator tick) runs with your ordinary
rights, not with the administrator's. Affinity is not offered on computers with more than 64
logical processors. *Search online* goes to Google unless `search.address` in the settings names
another address.

### Filter expressions (Processes)

Type anywhere in the list to start filtering. Terms are combined with AND; prefix a term with `-`
to exclude.

```
chrome                 name, command line, user, window title, service, description or exact PID
"my app"               exactly that text, blanks included
cpu>5  mem>200m  io>1m gpu>10  threads>100  handles>5000  age<1m
user:system  name:svchost  path:\temp\  cmd:--type=renderer  svc:dns  pid:1234
is:elevated  is:suspended  is:hung  is:app  is:service  is:packaged  is:32bit  is:critical  is:new  is:gpu
-is:windows mem>100    everything that is not a Windows process and uses more than 100 MB
```

Sizes take `b k m g t` (per second for `io`, `net` and `disk`), ages `s m h d`. A term the filter
does not understand empties the list and says why, rather than being ignored; *View > What the
filter understands* lists everything. A user that is only assumed (Windows does not tell an
unelevated program who owns a system process; for Windows' own programs in System32 it is taken
to be the system) is shown dimmed, and `user:` does not match it.

### Keyboard

| Key | Action |
|---|---|
| `Ctrl+F` / `F3` | focus the filter box (or just start typing) |
| `Ctrl+1` … `Ctrl+9`, `Ctrl+Tab` | switch view |
| `Del` / `Shift+Del` | end task / end process tree |
| `Enter` | show details for the selected process |
| `Space` / `Ctrl+Space` | select the focused row / add it to the selection or take it out |
| `←` `→` | collapse / expand, `Ctrl+Left` / `Ctrl+Right` collapse / expand all |
| `Ctrl+C` | copy selected rows, `Ctrl+Shift+C` copy image path |
| `F5` | refresh now, `Pause` freeze / resume updates |
| hold `Ctrl` | keep the lists still while you pick a row (graphs keep running) |
| `Ctrl+N` | run new task |
| `Ctrl +` / `Ctrl -`, `Ctrl` with the wheel | zoom in / out by one step, `Ctrl+0` back to 100 % |
| `Esc` | clear the filter / close the details pane |
| `Ctrl+R` / `Ctrl+Del` | on the Events page: start or pause capturing / discard what was captured |
| `Enter` / `Ctrl+Enter` | in a question: the marked button. Where the answer cannot be undone and concerns a process Windows depends on, `Enter` cancels and `Ctrl+Enter` goes ahead |

Holding `Ctrl+Alt+Shift` while Task Warden starts (or `taskwarden --reset-settings`) discards the
saved settings and starts from defaults; the old ones are kept beside them as `settings.ini.bak`.

### Without a mouse, and with a screen reader

Everything in the window can be reached and worked from the keyboard; a task manager is what is
left when the mouse, or the shell, is the thing that failed.

| Key | Action |
|---|---|
| `Tab` / `Shift+Tab` | the next / previous control: navigation, toolbar, list, its column headings, status bar. An outline shows where the keyboard is, in every colour scheme |
| `Space` or `Enter` | press the button, tick the box, choose the tab or the option under the outline |
| arrow keys | move inside a group: the pages in the navigation, tabs, options, column headings, the values of a graph, the splitter |
| `F10`, or `Alt` by itself | the Settings menu |
| menu key, or `Shift+F10` | the menu of the row, the column heading or the navigation entry under the outline |
| on a column heading | `Space` sorts; its menu has *Size to fit*, *Move left* and *Move right* |
| in a dialog | `Tab` stays inside it, `Enter` and `Esc` answer it, and the keyboard returns to where it was |

The window tells assistive programs what is in it through UI Automation: the lists as grids whose
rows are named after their first cell (the process), with their cells, headings, selection and
focus; buttons, boxes to tick, tabs, text boxes, menus, dialogs, graphs (named by their present
reading) and the messages that appear at the bottom, which are announced. This also works in safe
graphics. Nothing of it is built, and the library for it is not even loaded, while no such program
is listening.

With a contrast theme switched on in Windows the program takes its colours, whatever theme is
chosen in its own settings. The *Text size* setting of Windows (100 to 225 %) enlarges everything
in the window, as a larger display scale would. *Settings > Zoom* (80 to 200 %) does the same for
this program alone, on top of both; the choice is kept (`zoom` in the settings file).

What has been checked, and what has not: an automated client (`tests\access_test.cpp`) walks the
window of a running copy, finds a process by its name, reads its cells, works a dialog and the
menus, and ends a process of its own through the *End task* button. Narrator, the Magnifier and
input methods for Chinese or Japanese have not been tried on this build, and that is left for later:
take screen-reader support as built and machine-checked, not as proven in use. Not told to a
screen reader yet, because it is only drawn: the figures and headings beside the graphs on the
Performance page, the heading of the details pane, the counts in the toolbars, the captions above
the Counters chart and above the chain in History. Tooltips appear for the mouse only (their text
is what a screen reader gets as the control's description).

## Process history: where did a process come from

Task Warden writes down every process it learns of and keeps the record after the process has
gone: start and end time, PID, the parent's PID *and the parent's start time* (so a later process
that was given the same PID is never mistaken for the parent), program path, command line, user,
session, integrity level, exit code, and - looked up afterwards, if the file still exists - its
signer and SHA-256.

**How it learns of them, and what that takes.**

| | Without administrator rights | With administrator rights |
|---|---|---|
| Source | The process list, at every update (once a second as it comes) | The kernel's process events, as each process is created and as it ends |
| A process that lives for milliseconds | Missed if it starts and ends between two updates | Recorded like any other |
| Start and end times | Start exact (Windows keeps it); end to within one update, shown with `~` | Both exact |
| Exit code | When the process was still there to ask | Always |
| The process that really created it | Not available | Recorded; flagged when it is not the recorded parent |

The History page says which of the two is in effect, and each record says how it was learned.

**The History page** (`Ctrl+6`). *Timeline* lists the processes, newest first; the filter box
searches name, PID, command line, user, origin, signer and hash; *Short-lived* keeps those that
lived under ten seconds. Selecting a process opens the chain of who started whom underneath, from
the oldest ancestor on record down to the process: ancestors that have exited stay in the chain, a
parent that exited before its child is marked, and an ancestor nothing was recorded about is shown
as exactly that. *Export* writes the list as CSV or JSON: the same 28 columns in both, times in
UTC, what is not known left empty (`null` in JSON). In CSV a cell that a spreadsheet would take
for a formula gets an apostrophe in front, and line breaks become blanks; JSON has the text
unchanged.

**What really started it.** The parent Windows records is often only a go-between. Task Warden
names what stood behind it: the **service** (child of the Service Control Manager), the **scheduled
task** (child of the Task Scheduler: matched to the registered task by program and arguments), the
**startup entry** (a Run key or Startup folder entry behind a child of Explorer), **WMI**, a **COM
server** or **packaged app** started by the system's COM launcher, an **elevation** through a User
Account Control prompt, the **shell**, or **sign-in**. Where Windows does not record who asked a
go-between (WMI, COM), it says so rather than guess.

**Mother programs.** The *Mothers* view groups programs that start, launch others and exit, and
programs that stay and keep launching short-lived ones - the usual source of a console window that
flashes by. For each: how often it ran, what it started, and the nearest startup entry, task or
service up the chain that would start it again, with *Open file location*, *Disable what starts
it* (the entry is switched off the way Windows does it, never deleted; services Windows cannot
run without are refused) and *End the tree*.

**Capture from boot** (off as it comes; *Settings > Process history*, or the *From boot* button).
To catch what runs before Task Warden does - at start-up, at sign-in, or whenever it is not
running as administrator - Windows itself can be told to record process starts into a small trace
file. Three ways to do that were weighed:

| | Boot-time trace session (chosen) | A service of our own | A sign-in entry that starts a recorder |
|---|---|---|---|
| Sees processes from | The moment the kernel starts tracing, before any service | After the service starts: early services and drivers' helpers are missed | After sign-in begins: everything before, and the first sign-in programs, are missed |
| Code of ours running with system rights | None: the kernel does the recording | A service running as SYSTEM, all the time - something to attack and to fail | None |
| Works without administrator rights | No (to switch on, and to read) | No (to install) | Yes, but then sees only what a sample sees |
| Cost | A fixed ring of disk space, no process | A process, memory, a service to keep updated | A process per signed-in user |

So it is two entries under `HKLM\SYSTEM\CurrentControlSet\Control\WMI\Autologger`: one session
with the documented `Microsoft-Windows-Kernel-Process` provider (path, parent, exact times, exit
code; any supported Windows) and one in system-logger mode with the system process provider (the
kernel's own events, which add the command line and the account; Windows 11 and Server 2022 or
later). Each writes a ring of fixed size (16 MB and 32 MB) under `%SystemRoot%\System32\LogFiles\WMI`
- readable by administrators only, because it holds every account's command lines - and is set to
carry on over a fast-startup shutdown. A copy of Task Warden running as administrator reads the
rings into the history (when it starts, and from the History page's menu). Switching it off
removes the sessions, their registry entries and their files; so does uninstalling. Building or
running Task Warden never switches it on.

**Size and place.** In memory: the newest 20,000 records. On disk: plain tab-separated files (the
first line names the format; a busy day has several files), kept for 7 days (1, 7, 30 or 90:
*Settings > Process history > Keep for*) and at most 64 MB for all of them together. A copy without
administrator rights keeps them in `%LOCALAPPDATA%\Task Warden\history`. A copy with administrator
rights keeps its own in `%ProgramData%\Task Warden\history`, which only administrators can read:
it sees every account's command lines, and a file that ordinary programs can write is not
something it should read back. The two do not see each other's records. One copy at a time writes
(the others say so and keep theirs in memory). *Keep on disk* off keeps the history only while the
program runs; what was kept before is still shown. Files of the earlier place
(`%APPDATA%\Task Warden\history`) are neither read nor deleted.

On the command line: `tw history`, `tw ancestry`, `tw mothers` (below).

## Outside the window

**Taskbar readout.** While Task Warden runs (in the notification area is enough), a small readout
sits on the taskbar just left of the notification area's arrow: CPU, memory and network up/down
as it comes; GPU, GPU memory, GPU temperature, CPU load (threads wanting a processor, one-minute
average), CPU frequency, ping (google.com unless you name another host), disk activity, how full
the drive is that Windows is on, and battery can be ticked from its right-click menu or under
*Settings > Taskbar readout*. So can *Connectivity*: a row of marks, one for each ping of the last
two minutes, green to amber as the answer took longer, short and red where none came. Nothing is
sent to the host unless Ping or Connectivity is ticked. A click opens Task Warden; *Hide this readout* hides it.

Windows 11 has no supported way for a program to put its own content into the taskbar (the
"toolbars" of earlier versions are gone, and injecting into Explorer is exactly the kind of thing
Task Warden will not do). The readout is therefore a separate window of Task Warden's own, kept
over the taskbar's free space. What that means:

- It never covers a taskbar button. Where the buttons end is read through UI Automation whenever
  a program opens or closes a window; with little room the readout shows fewer items, with none it
  hides. For about a second after a window opens, while the new layout is being read, it steps
  aside unless there is room to spare.
- It never takes the focus: its window cannot be activated, and a click on it activates nothing.
- It hides while the taskbar is hidden (auto-hide) or covered by a program that fills the screen.
- It is only on the main taskbar, and only on a horizontal, left-to-right one.
- After a click on the taskbar, Windows puts the taskbar in front of it for an instant.
- It follows the taskbar's light or dark setting, not its accent colour or transparency exactly.

**Overlay on full-screen programs** (off as it comes; *Settings > Overlay on full-screen
programs*). A panel in a corner of the screen while the program in front fills it: that program's
name with its own CPU, GPU and memory, then the figures you ticked. `Ctrl+Shift+F10` switches it
off and on (other combinations under Settings). Clicks go through it to the program underneath.

It is an ordinary window shown by the window manager. Nothing is injected into the game and no
graphics call is hooked, so anti-cheat software has nothing to object to and the game cannot be
destabilised by it. The price:

- It shows over borderless and "full-screen optimised" programs - most current games. A program in
  **true exclusive full screen** draws straight to the display, past the window manager; nothing
  outside that program can draw over it, and the overlay does not appear.
- Any window over a game makes Windows compose the picture instead of handing the game's frames
  straight to the display, which can cost a little latency, and on some setups variable refresh
  rate, while the overlay is showing. The hotkey takes it away.
- It shows no frame rate: measuring that from outside needs either code inside the game or a
  kernel trace.

**Close to the notification area.** *Settings > Close to notification area* makes the close button
hide the window instead of ending the program (as *Minimize to notification area* does for
minimizing). *Exit Task Warden* in the notification area menu and
in Settings always ends it.

## Installing

Task Warden runs from any folder. *Settings > Install on this computer* (or `taskwarden --install`)
copies it to `%ProgramFiles%\Task Warden`, registers it under *Apps*, adds a Start menu shortcut and
moves the sign-in entry and the Task Manager replacement, if they were set, to the installed copy.
Installing over a running copy works: the running one carries on, notices the other build and
offers to restart with it. The Settings menu offers *Update the installed copy* when the installed
one is known to be an older build, and *Replace the installed copy* for any other that is not the
same build (see *The build number* under *Building* for what "the same" means).
`taskwarden --uninstall` (or *Apps > Uninstall*) removes the program, its entries and the capture
from boot; it leaves your settings and history where they are and says where that is. If another
task manager had Ctrl+Shift+Esc before Task Warden was given it, that program is remembered and
gets it back when the setting is switched off or Task Warden is uninstalled.

*Use Task Warden instead of Task Manager* is never switched on by installing: it is a setting you
turn on yourself (Windows asks for administrator rights when you do), and installing only keeps it
as you had it.

Every build has a number. It is in the About box, in the Settings menu, in the file's properties
and in `tw version`, which also says which build is installed and which one Ctrl+Shift+Esc starts.

## Administrator rights

Everything works unelevated for your own processes. Restart as administrator (shield button, or
Settings) to:

- inspect and control processes of other users and the system,
- capture file / registry / network activity in **Events**,
- see every process start in **History** the moment it happens, and read the capture from boot,
- get per-process network and disk attribution columns (`Net send`, `Net receive`, `Disk read`,
  `Disk write`),
- control services, close other processes' connections, and replace Task Manager (Ctrl+Shift+Esc).

A copy with administrator rights does not hand those rights on by accident: what it opens for you
runs with your ordinary rights (through Explorer; without Explorer, with the rights of your other
programs), and *Run new task* gives administrator rights only when its box is ticked.

## Security

A task manager is a tempting target: it often runs as administrator, it reads what other programs
put in their names, command lines and files, and Windows starts whatever stands in for Task Manager
with administrator rights without asking. What Task Warden does about that:

- **Built with** control-flow guard, checked exception continuation, hardware shadow-stack
  compatibility, high-entropy address randomisation, no-execute data, stack-overrun checks and the
  compiler's additional security checks (`/sdl`); warnings, including those about narrowing
  conversions in the core, are errors. The programs name no folder of the machine they were built
  on, and the same sources give the same bytes.
- **DLLs come from System32 only** - never from the program's folder, the current folder or the
  PATH - for the import table, for delay-loaded libraries and for explicit loads. Extension points
  (AppInit DLLs, other programs' hook DLLs) are switched off, only system fonts are used, and a
  corrupted heap ends the process.
- **An action is aimed at one process.** A process is known by its id and its start time; the
  program opens it, checks on that handle that it is the one that was meant, and acts through the
  handle. A handle in another process is closed only after the object behind it has been compared.
- **The programs that are handed out have no test switches at all.** What the tests need inside a
  program (scripts that work the window, deliberate failures, a sandbox for the installer) is in
  source files that only the test programs are linked with, and the build fails if a program that
  is handed out knows one of those switches. A switch such a program does not know ends it with
  nothing done. The test programs, which are not handed out, take no test switch when they have
  administrator rights, refuse to be installed and refuse the role of Task Manager's stand-in.
  Started as that stand-in, the real program reads nothing after Task Manager's own path.
- **The Task Manager stand-in is only ever the installed copy**, in a folder that takes
  administrator rights to change. A copy in a downloads folder refuses the role. Another task
  manager that had the role is remembered and gets it back.
- **The elevated helper** (installing, the Task Manager switch, capture from boot) reports back
  through a pipe with an unguessable name that admits the system and administrators only and
  accepts one connection, from the process that was started. It never writes to a path from its
  command line. What it installs is copied through file handles held open throughout; the `tw.exe`
  it installs has to be the one this `taskwarden.exe` was built with (its SHA-256 is part of the
  program); once builds are signed, only files signed by the same publisher are installed.
- **With administrator rights**, links created by unprivileged users are not followed (Windows'
  redirection guard); the settings folder is taken from the machine's list of profiles rather than
  from the environment, and nothing is read or written there if it is, or lies below, a link;
  files are opened as plain files only (no links, no second names); the process history is kept
  where only administrators can write; and a copy that does not run from the installation folder
  keeps its own file open, so that what gets started again after a crash is the file that was
  started.
- **What it starts for you** it starts by full path. *Run new task* looks a bare name up in
  System32, the Windows folder, the registered programs and the search path - for a start with
  administrator rights only in the first three - and never in the current folder.
- **The pipes** that copies of the program find each other by admit the system, administrators
  and the user only. Before a hung copy is replaced, or handed the right to come to the front, it
  is verified to be the same program file. The rescue desktop gets a random name and the same
  restriction for each use.
- **Other programs' text is treated as text**: process names, command lines and paths are length-
  and bounds-checked where they are parsed (event payloads, executable resources, PNG logos,
  shortcuts, history files); what goes to a console has its control characters taken out; in CSV
  exports a cell that begins like a formula is written as plain text.
- **Other programs' files are checked before Windows sees them.** Version blocks, icon
  directories, PNG pictures, package manifests and shortcuts are read by Task Warden's own code,
  which checks every length; an icon in PNG form is decoded by that code and not handed on; a
  bitmap icon and a version block reach Windows' own functions only after their headers and
  lengths have been checked against the size of the resource. A copy with administrator rights
  goes further: it shows the general icon for files that are not programs, does not fall back on
  the shell's icon extraction for files in folders a user can write to, and does not ask the
  shell for the logo of a packaged app outside the Windows folder.

**What remains exposed**

- Builds are not signed yet, so the administrator prompt shows "unknown publisher" and cannot
  vouch for the file being elevated. Whoever can replace the file you are about to install can
  have their own installed. Signing closes this; the installer's publisher check is already there.
- A copy with administrator rights reads the icon, the version resource, the signature and, for
  packaged apps, the logo of every program that runs, also of programs that somebody without those
  rights has put there. Four things are still done by Windows with what such a file contains:
  turning a checked bitmap into an icon (`CreateIconFromResourceEx`), taking the texts out of a
  checked version block (`VerQueryValue`), checking a signature (`WinVerifyTrust`), and reading the
  resource index of packages in the Windows folder (`SHLoadIndirectString`). A defect in one of
  those can be reached by a program without rights. Task Manager and Process Explorer have the
  same exposure. Who does not want it can run Task Warden without administrator rights. A helper
  process without rights (low integrity, in a job, plain data back over a pipe) would close this.
  It is not built, by decision: a second process and a channel to it are two more things that
  can fail in a program that has to work when Windows is damaged.
- With the taskbar readout on, Task Warden asks Explorer where the buttons on the taskbar end,
  through UI Automation, and a copy with administrator rights asks the same way: it then reads
  an answer made by a program with fewer rights. It asks only a taskbar that belongs to the shell
  process, not while that hangs, with time limits (one second to connect, two to answer), and for
  the rectangles of buttons and nothing else. A helper without rights would close this as well,
  and is not built for the same reason. *Settings > Taskbar readout* switches the readout off, and
  with it the question.
- Elevation of the same user is a convenience boundary on Windows, not a strong one. An elevated
  Task Warden reads settings that unprivileged programs of that user can write; they are parsed
  defensively, but a program that can already run as you can change your settings.
- With *Resolve network addresses to host names* on (as it comes), showing the Network page asks
  the name service for the names of the remote addresses. Whoever runs that service, and the
  owners of those addresses' name zones, can see that somebody asked. *Settings* switches it off.
- The system *Save as* dialog loads third-party shell extensions into the process, also when it
  runs as administrator.
- Another program of the same user can occupy the names copies find each other by; the cost is a
  delay of a few seconds before Task Warden comes up beside it, not control over it.
- A process can lie about itself (its command line and window title are its own to write), and
  what kernel-level malware hides from Windows is hidden from Task Warden too.
- Not switched on, deliberately: strict handle checks, a ban on dynamic code and a Microsoft-only
  signature policy for loaded DLLs. Each would end the program, or break the system dialogs it
  hosts, in situations a rescue tool has to survive.

`tools\tests\security-tests.ps1` checks the above, including a planted copy of every DLL the programs
can ask for, none of which may load.

The readers of other programs' bytes - PNG pictures with their decompression, icons, version
resources, package manifests, shortcuts, history files, trace events and the settings file - have
fuzz targets in `tests\fuzz`, built with AddressSanitizer and libFuzzer (`-DTW_FUZZ=ON`). Before
this release each target ran for an hour on one laptop, all eight side by side, starting from the
142 hand-made inputs in `tests\fuzz\corpus`: from one million inputs (history files) to 46 million
(PNG), 96 million in all, after shorter runs with another 28 million. None failed. Replaying the
hand-made inputs had found one defect before that, an overflow in reading the colour depth of an
icon; it is mended and its input is in the corpus. The build workflow replays the corpus and runs
each target for a minute on every change.

## Command line

```
tw ps [-s cpu|mem|io|...] [-n N] [-f text] [-u user] [-c] [-w [sec]] [--json|--csv]
tw tree | top | info <pid|name>
tw kill <pid|name>... [--tree] [--yes] [--force] [--dry-run]
tw kill --kernel-only <pid> [--tree] [--dry-run]     the rescue console's way of ending one process
tw suspend | resume <pid|name>  |  tw priority <pid|name> <low|below|normal|above|high|realtime>
tw sys [--json] | ports [filter] [--listen] | services [filter] [--running] [--drivers] | startup [--all]
tw modules | env | handles <pid|name> | find <text> | locks <file> | dump <pid|name> [file] [--full]
tw trace [file reg net proc image disk | all] [--filter words] [--pid N] [--seconds N] [--quiet]   (administrator)
tw history [words] [--since 2h] [--last N] [--json|--csv]   every process that started, also those that have gone
tw history watch [--seconds N]     record and print starts and ends here and now (every one, as administrator)
tw history export <file.csv|file.json> [words] [--since 2h]  |  tw history clear --yes
tw history boot [status|on|off|import|trial]   capture from boot (on, off, import, trial: administrator)
tw ancestry <pid|name>             who started it, and who started that, including ancestors that have exited
tw mothers [--json]                programs that start others and leave, and what would start them again
tw taskbar | ping <host> | window-at <x> <y>   what the taskbar readout and the window finder go by
tw bench [--samples N] [--gpu]     what sampling costs on this machine, and where the time goes
tw version                         this build, the installed build, and which one Ctrl+Shift+Esc starts
tw rescue-console                  interactive console that needs only ntdll and kernel32
tw help [command]                  everything a command takes
```

Every command takes `--out <file>`. A name that begins with `-` goes after `--`.

`tw` says what it did not do. Exit codes: **0** done; **1** something that was asked for was not
done, or what was named is not there; **2** the command line is wrong and nothing was done (an
option it does not know, a missing value, a word too many); **3** what was printed is not
everything, and the message says what could not be looked at. `tw kill --kernel-only` has its own:
0 done, 1 Windows refused, 2 no such process, 3 left alone because Windows cannot run without it,
4 the processes could not be listed, 5 left alone because Windows does not say whether it can.

`tw kill` and `tw suspend` refuse system-critical processes, and the console they run in, unless
`--force` is given; `tw kill` asks before it ends several, accepts `y` or `yes` only, and never
assumes consent when its input is not a terminal. `--dry-run` ends nothing and says what would be
ended. What comes from other programs is printed without its control characters; `--csv` guards
cells that a spreadsheet would take for a formula, `--json` leaves every text as it is.

`taskwarden.exe` options: `--page <name>`, `--filter <text>`, `--hidden` (start in the notification
area), `--new-instance`, `--safe-mode`, `--reset-settings`, `--summon` (come to the front by force),
`--rescue-screen` (open the rescue screen), `--rescue-console`, `--scroll smooth|jump` (for this run
only), `--install [--taskmgr on|off|keep]`, `--uninstall`, `--boot-capture on|off`.

A word on the command line that begins with `-` or `/` and is none of these ends the program with
nothing done: a message when a person started it, exit code 2 either way.

`taskwarden-test.exe` and `tw-test.exe`, which the build makes beside the two programs and which
are not handed out, are the same programs with what the test suites need added: `--sandbox <folder>`
(a copy that lives entirely in that folder: it installs there, keeps its settings and history
there and uses a registry key of its own), `--instance-name <name>` (a copy that finds only copies
with the same name), `--screenshot`, `--size`, `--scale`, `--delay`, `--do <script>`, `--log`,
`--timing <file>` (write the startup timeline and frame statistics on exit), `--install-log`,
`--no-recover`, `--debug-fail gdi,edit,menu,window,core,dll:<name>` (pretend Windows cannot supply
these), `--debug-exhaust gdi|user[:early]` (really use up the handle quota),
`--debug-crash ui|thread|stack|throw|fastfail|heap`, `--debug-budget 0..3`, `--debug-verify-present`
(read the window back after every frame and compare it with the frame), `--debug-verify-frames`
(draw every frame that was made in place again, whole, and compare; with `--timing <file>` the two
frames that differ most are kept beside that file as pictures), `--debug-copy-whole`,
`--debug-no-move`, `--debug-no-quiet-frames`, `--debug-readout` (let a sandboxed copy show the
taskbar readout). Their window says `Task Warden [test]`. Without a sandbox they read your settings
and write none, keep no history files and change nothing on the machine.

## Building

Requirements: Visual Studio Build Tools (C++ workload) with the Windows 10/11 SDK, and CMake.

```powershell
.\build.ps1                 # Release -> build\release\taskwarden.exe, tw.exe, SHA256SUMS.txt (and the two test programs)
.\build.ps1 -Config Debug
.\build.ps1 -Clean
.\build.ps1 -Install        # build, then install (Windows asks for administrator rights)
.\build.ps1 -Number         # a build to hand out: gives the sources the next build number
.\build.ps1 -CheckNumber    # builds nothing: does buildnumber.txt belong to these sources? (exit code 0 or 1)
```

No third-party libraries are used. The system libraries are listed, with what each is for, in
`CMakeLists.txt`. Warnings are errors. A build makes four programs: the two that are handed out,
and `taskwarden-test.exe` and `tw-test.exe`, linked from the same object files plus `src\hooks`,
for the test suites. The sums and `-Install` know only the first two, and the build fails if one
of those knows a switch of the test programs. The build is reproducible: the same sources with
the same compiler and SDK give the same bytes, and `SHA256SUMS.txt` beside the programs says
which.

**The build number.** `buildnumber.txt` holds a number, the fingerprint of the sources that have
it, and when they were built. Only `build.ps1 -Number` writes it, for a build that is handed out;
the file is committed together with the sources. An ordinary build leaves it alone: of the numbered
sources it is that build, of anything else it calls itself, for example,
`build 67 + local changes (7f53bece24e5)`. The number therefore says "the latest" only among
builds that were numbered; two copies are *the same build* when their fingerprints agree and
*another build* when they do not, and one is called older or newer than the other only when both
have a number of their own. `tw version`, the About box and the file's properties show the number,
the fingerprint, the configuration and the compiler and SDK it was made with.

Options of CMake beside the usual: `TW_BUILD_TESTS` (the console tests), `TW_ANALYZE` (the
compiler's static analysis for the core and the toolkit, its warnings errors), `TW_ASAN` (the
libraries and the console tests under AddressSanitizer), `TW_FUZZ` (the fuzz targets in
`tests\fuzz`). `.github\workflows\build.yml` runs all of them on every push.

The C++ sources are laid out by clang-format 20.1.8 as `.clang-format` says (120 columns; comments
stay as they were written), and the workflow fails for a file that is not: run
`clang-format -i` over what you changed.

### Tests

```powershell
.\tools\tests\run-all-tests.ps1                 # every suite below, one after the other; -List says what each is for
.\tools\tests\core-tests.ps1                    # the console tests of the modules (tests\*_test.cpp): builds and runs them
.\tools\tests\install-tests.ps1                 # installing, updating, the Task Manager switch, settings - in a sandbox
.\tools\tests\history-tests.ps1 [-Elevated]     # the History page, its files, the tw commands, capture from boot
.\tools\tests\readout-tests.ps1 [-FullScreen]   # the taskbar readout and the overlay (shows them for real, briefly)
.\tools\tests\security-tests.ps1 [-Elevated]    # mitigations, planted DLLs, the stand-in, the elevated helper
.\tools\tests\rescue-tests.ps1                  # damaged libraries, exhausted handles, memory limits, crashes, hung full-screen windows
.\tools\tests\ui-tests.ps1                      # covered windows, the window finder, dragging columns, a page that fails, zoom
.\tools\tests\present-tests.ps1                 # every frame read back from the window and compared
.\tools\tests\shipped-tests.ps1                 # the programs that are handed out: no test switches, start-up and summon timing
.\tools\tests\elevated-tests.ps1                # the parts that need administrator rights: Windows asks once
.\tools\tests\boot-check.ps1                    # after a restart with the capture from boot on: was it recorded, is it read
```

Each suite runs its copies in a sandbox or under names of their own, in a profile of its own, and
stops only what it started. None changes your settings, your history or what is installed.
`tools\README.md` says for each script what it shows on screen and how long it takes. A result
line reads `PASS`, `FAIL` or `SKIP`; the last line of a suite counts them; the exit code is 0 only
when nothing failed.

Security software will notice the tests, because a task manager is tested against what misbehaves.
The rescue suite runs a copy of its own test helper under the name `lsass.exe` from the test output
folder for about a second, to show that protection goes by the file and not by the name. The unit
tests start the real `lsass.exe` suspended, ask about it and end it before it runs an instruction.
Test programs are crashed and starved of handles and memory on purpose, one group shows a desktop
of its own for a few seconds, and with administrator rights the suites start kernel trace sessions.
None of it touches the processes Windows itself runs. Where a scanner refuses one of these, the
check is skipped and says so.

### Measuring

```powershell
.\tools\dev\measure-startup.ps1 -Runs 5    # time to first frame / to data, memory, threads, modules
.\tools\dev\threads.ps1 -Seconds 15        # CPU per thread of a test copy, or of a running one
.\build\release\tw.exe bench               # cost of one sample and where it goes
```

Two things were measured once with programs made for the purpose, and decided: hand-written
assembly for the renderer's inner loop is not used (0.196 ns per pixel against 0.204 ns for the
compiler intrinsics that ship, on a loop that is a small part of a frame: a 4.4 ms frame is 2.5 ms
GDI text, 0.8 ms copying to the window, 1.1 ms our own code); and having Windows move pixels that
are already in a window costs the graphics card about three quarters of sending them again, which
is what the scrolling above is built on.

### Checking the UI without a screen

`tools\dev\shot.ps1` renders any page offscreen to a PNG and can drive it with a script (clicks,
keys, menu choices, assertions in a log); `tools\dev\sheet.ps1` tiles screenshots into a contact
sheet; `tools\dev\gallery.ps1` renders every page in every graphics tier (including the console
fallback) into one local page; `tools\dev\winshot.ps1` captures the real window.

## Layout of the source

```
src/core     data collection, no UI: process sampler (native NT process list) with its lookups lane,
             system statistics with their slow lane, GPU figures from the graphics kernel,
             services, startup entries, connections, performance counters, per-process inspection,
             file version/signature/icons, PNG codec, kernel event tracing, process history and
             the capture from boot, the installer, hardening, taskbar lookup, ping
src/ui       a small toolkit: software canvas (rasterizer + GDI text + built-in font), widgets,
             virtualised table, graphs, dialogs, self-drawn menu and text input for safe graphics,
             keyboard focus, and what a screen reader is told (UI Automation)
src/views    the pages listed above, and the interfaces a page gets its services and its host
             through; nothing here knows the main window
src/app      the application object (made in main and handed on, never global), main window,
             settings, the taskbar readout and the overlay, the rescue screen
src/cli      tw.exe
src/hooks    what the tests need inside the programs (scripts for the window, deliberate failures,
             the sandbox); linked only into taskwarden-test.exe, tw-test.exe and the console tests
tests        console tests of the modules and the fuzz targets (tools\tests\core-tests.ps1, or -DTW_BUILD_TESTS=ON)
tools        tests (the suites and what they need), dev (pictures, measurements), gen (what
             makes checked-in files); tools\README.md lists every script
```

`core` uses none of the others; `ui` uses `core`; `views` use `ui` and `core`; `app` uses all three;
`tw` uses `core` alone. The build fails when a file includes a header of a layer it may not use.

Settings are stored in `%APPDATA%\Task Warden\settings.ini`. Where the process history is kept is
said under *Process history*.

## Known limits

- Kernel event tracing (Events page file/registry/network capture, per-process network and disk
  columns) needs administrator rights; Windows does not offer it to standard users.
- Unelevated, Windows does not reveal the owner of system processes. For Windows' own programs in
  System32 that run where Windows runs them, the User column shows the account they are known to
  run as, dimmed, as an assumption; for everything else it is left blank.
- Closing IPv6 TCP connections is not possible (Windows has no API for it).
- Startup tasks of packaged apps are listed on the Startup page but cannot be switched there
  (Windows keeps that switch in its own Settings). Not listed at all: services and drivers (see the
  Services page), Winlogon and Active Setup entries, shell extensions.
- Wi-Fi SSID and signal strength require the Windows location permission.
- Per-process GPU figures and the live clock speed come from Windows performance counters; if those
  are broken on a machine the GPU column stays empty and the base clock speed is shown, while the
  adapter-level GPU graphs (read from the graphics kernel) keep working.
- In safe graphics the text boxes have no selection or IME composition, and menus cannot extend
  past the window edge (long ones scroll).
- The program is in English only. Dates are always shown as year-month-day with 24-hour time, the
  same in the window, in `tw` and in exported files; numbers follow the regional settings as they
  were when the program started.
- An icon is read at 64 pixels at the most, so above 400 % scale icons are drawn enlarged.
- What no program run by an ordinary user can do, Task Warden cannot do either: end a process
  Windows protects (anti-malware, some anti-cheat services), end another user's or an elevated
  process without administrator rights, or outrank a real-time priority process.
- Task Warden can only act once Windows has started it. Ctrl+Shift+Esc reaches it through the
  *Use Task Warden instead of Task Manager* setting. A program that is being started needs Windows
  three times before its own speed counts: to load it, to connect it to the window system, and to
  give it the theme data. Each of those is a question to Windows' own processes, which run at
  ordinary priority. On a machine whose every processor is taken by high-priority work they do not
  get their turn, and a new copy - of this program, of Task Manager, of anything - appears after
  ten to twenty-five seconds instead of a twentieth of one (measured: up to 23 s to load, up to
  15 s for the window system, up to 14 s for the theme service; the program's own part stays
  under a fifth of a second). A copy that is already running (*Start when I sign in*, *Close
  button hides to the notification area*) needs none of the three when it is called by a click on
  its icon in the notification area. Called by Ctrl+Shift+Esc it does better than a fresh start,
  but not as well: Windows first starts a second copy, which passes the call on, and that second
  copy has to be loaded and connected like any other program.
- Given less memory than it takes to start (about 22 MB, tried with a limit set on the process),
  about one start in twenty ends at once with a fail-fast from inside the process, which leaves no
  note: whether that is Windows' code or this program's is not known. With 24 MB it starts every
  time and then makes do.
- With memory gone altogether, a thread that is being started at that very moment can still end
  the program: the C runtime asks for a little memory of its own when a thread starts, and gives
  up when there is none. The threads that are there already are safe, and the extras are paused
  while memory is short (see *Budget*), so that few threads are started then.
- A hung window that Task Warden comes in front of is not always minimized; it stays behind.
- Task Warden's own drawing appears in the GPU column under `csrss.exe`, not under `taskwarden.exe`:
  Windows does the copying to the graphics card on behalf of every classically drawn window and
  books it there. It is small while the window sits still and rises while you scroll (a few percent
  of the 3D engine at an ordinary pace; less with smooth scrolling off).
- Process history without administrator rights misses processes that start and end between two
  updates, and cannot say which process really created one (see *Process history*). Windows does
  not record who asked WMI or a COM launcher to start a program; the history says "not recorded".
- The capture from boot was built against Microsoft's documentation and tested with sessions
  started by hand that are configured identically; that Windows starts those sessions during a
  real boot has not been tried on the machine it was developed on. `tw history boot status` shows
  whether each session started when Windows last did, and `tools\tests\boot-check.ps1`, run as
  administrator after a restart with the capture on, checks the whole of it. Each start of Windows begins a new recording
  in place of the last one, so what a boot recorded has to be read (a copy with administrator
  rights does that when it starts) before the next.
- The taskbar readout and the overlay have the limits listed under *Outside the window*. There is
  no CPU temperature: Windows offers none without a vendor driver; the temperature shown is the GPU's.
- On the rescue screen, shell features (open file location, properties, the system Save dialog,
  running as administrator) are not offered: they would open on the desktop the user cannot see.

## Licence

Copyright (C) 2026 CODE S.A.R.L

Task Warden is licensed under the GNU General Public License v3.0. Additional term under section
7(b): modified versions must preserve the attribution 'Based on Task Warden,
https://github.com/Code-S-A-R-L/task-warden' in the About box and in the legal notices they display.

The full licence text is in `LICENSE`, the notice in `NOTICE`. The program comes with no warranty.
The About box (Settings > About Task Warden) shows the same notices and the attribution line.

## Third-party material

The built-in fallback font (`src/ui/builtin_font.h`) is a bitmap rendering of ASCII and Latin-1 from
Cascadia Mono (regular and bold, at two sizes), (c) Microsoft Corporation, licensed under the SIL
Open Font License 1.1. `tools\gen\make-font.ps1` regenerates it. The font's licence is reproduced in
`THIRD-PARTY-NOTICES.md`.
