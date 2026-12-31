# The scripts

- `tests`: the test suites, the library all scripts here share (`testlib.ps1`), and the sources of the
  programs the suites work with (`helpers`)
- `dev`: for working on the program: pictures of it, measurements, a quiet build
- `gen`: what makes files that are checked in

All of them need Windows PowerShell 5.1 and find the repository, the build and each other by themselves,
whatever folder they are started from. The suites test the Release build in `build\release`: run
`.\build.ps1` first. What they need beside it, they build in `build\coretests`.

A build makes two pairs of programs. `taskwarden.exe` and `tw.exe` are handed out. Most suites drive
`taskwarden-test.exe` and `tw-test.exe`, which are made of the same object files with `src\hooks` in
addition: a sandbox, a script for the window, failures made on purpose, measurements. What only the files
that are handed out can answer is asked of those: `shipped-tests.ps1`, `security-tests.ps1`, and
`tests\programs_test.cpp`, which looks into them.

**On a machine in use.** No script here changes your settings, your process history or what is
installed: test copies of Task Warden have a profile, or a sandbox, of their own. A script ends only what
it has started, also when you interrupt it. What you may notice is the screen, which is what the third
column is about:

- *nothing to see*: no window
- *windows*: test windows show now and then. They do not take the focus: go on working, but not on
  top of them
- *takes the screen*: the screen is taken for some seconds at a time. Do not work meanwhile

The times are rough.

## tests

Exit code 0: nothing failed. 1: something did, or nothing was checked; with `-FailOnSkip` also when
something was skipped. `-Only a,b` runs some of the groups of a suite (its first lines say which there
are). What a run leaves to look at is in `build\tests\out`.

| Script | What it is for | On a machine in use | Takes |
|---|---|---|---|
| `run-all-tests.ps1` | all suites, one after the other; `-Screen` and `-Elevated` add the parts that need those; `-List` only says what every script is for | windows, some of which come to the front | 20 minutes, more the first time |
| `core-tests.ps1` | the console tests of the modules (`tests\*_test.cpp`) | nothing to see; one keeps a processor busy for half a minute | 5 minutes, more the first time |
| `shipped-tests.ps1` | the programs that are handed out: that they know no test switch, and how quickly they come up and to the front | windows, some of which come to the front | 1 minute |
| `install-tests.ps1` | installing, updating, the Task Manager replacement, the sign-in entry, saved settings; all of it in a sandbox | windows | 2 minutes |
| `history-tests.ps1` | the process history: its page, its files, the `tw` commands, capture from boot | windows | 1 minute |
| `readout-tests.ps1` | the readout on the taskbar; with `-FullScreen` the overlay as well | a small window on the taskbar; `-FullScreen` takes the screen for half a minute | 1 minute |
| `security-tests.ps1` | what the program refuses to be talked into: planted DLLs, its command line, pipes, links, exports | windows, one of which comes to the front | 2 minutes |
| `rescue-tests.ps1` | damaged libraries, exhausted handles and memory, crashes, programs that resist being ended | windows and consoles; group `cpu` takes every processor for 8 seconds | 6 minutes |
| `rescue-tests.ps1 -Only summon,exclusive,rescue` | hung full-screen programs, the rescue screen | takes the screen | 2 minutes |
| `ui-tests.ps1` | covered windows, the window finder, dragging columns, a page that fails | windows, in front of yours for half a minute | 2 minutes |
| `present-tests.ps1` | every frame read back from the window and compared | windows | 2 minutes |
| `elevated-tests.ps1` | the parts that need administrator rights: Windows asks once. Runs `history-tests.ps1` and `security-tests.ps1` with `-Elevated`, and `elevated-selftest.ps1` | nothing to see | 2 minutes |

Not run by themselves: `testlib.ps1` with `testlib.cs`, the parts `rescue-tests.*.ps1`, and
`kernel-functions.txt`, the list of functions the programs may need in order to start. `helpers` has
`victim.cpp`, a program that misbehaves on request, and `planted.cpp`, a DLL that says who has loaded it.
Both are targets of `CMakeLists.txt`, and are built when a suite asks for them.

## dev

| Script | What it is for | On a machine in use | Takes |
|---|---|---|---|
| `build-quiet.ps1` | runs `build.ps1` and prints only errors and the final line | nothing to see | as long as the build |
| `shot.ps1` | a picture of any page, drawn off screen, also after a script of steps | nothing to see | 5 seconds |
| `winshot.ps1` | a picture of the real window | a window | 10 seconds |
| `gallery.ps1` | every page in every graphics tier, on one local page that it opens | a console for ten seconds | 1 minute |
| `sheet.ps1` | puts several pictures onto one sheet | nothing to see | a second |
| `measure-startup.ps1` | time to the first frame and to the first data, memory, threads, modules | a window | 10 seconds for each run |
| `threads.ps1` | processor time of each thread, of a test copy or (`-ProcessId`) of one that is running | a window, or nothing | 20 seconds |

Used by the others: `msvc-env.ps1` (the compiler's tools, and the builds the tests need),
`run-program.ps1` and `console-drive.ps1` (keys typed into the console of another program).
`coreprobe.cpp` is a program that prints what the core finds out about a file, a process or this
computer; it is built with the tests (`build\coretests\coreprobe.exe`).

## gen

| Script | What it makes | On a machine in use | Takes |
|---|---|---|---|
| `make-font.ps1` | `src\ui\builtin_font.h`, from the Cascadia Mono that is installed | nothing to see; replaces a checked-in file | a minute |
| `make-icon.ps1` | `res\taskwarden.ico` | nothing to see; replaces a checked-in file | a few seconds |
