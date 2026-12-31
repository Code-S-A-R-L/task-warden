# Part of rescue-tests.ps1, which dot-sources it: what the program needs is damaged, used up or taken.
# Everything here is drawn off screen, but for the consoles of "exhaust" and the windows of "cpu".
Set-StrictMode -Version Latest
if (-not (Get-Command Invoke-Section -ErrorAction SilentlyContinue)) { throw 'this is a part of tools\tests\rescue-tests.ps1: run that' }

# A picture run of the size and look all of these have.
$pictureRun = @('--size', '1100x700', '--scale', '1', '--theme', 'dark')

# A tour of every page, which writes down where it is each time.
$tourPages = @('Performance', 'Network', 'Services', 'Startup', 'Events', 'Counters', 'Find', 'History', 'Processes')
$tourSteps = 'wait:2500;' + (@($tourPages | ForEach-Object { "$(Get-ControlStep "page.$($_.ToLowerInvariant())");wait:900;state:" }) -join ';') + ';details:;wait:900;state:'
# The long tour goes on from there: every tab of the details (of this script's own process), the
# dialogs the Settings menu, Ctrl+N and the readout's menu open (each is given up with Esc), the Settings
# menu itself, the readout's, and the one of the notification area icon ("traymenu:" makes it as a click
# there does, without showing it, and carries out the two of its choices that put nothing on the screen).
$detailTabs = @('overview', 'threads', 'modules', 'handles', 'network', 'environment', 'security', 'windows')
$dialogs = @("$(Get-ControlStep 'about');settings:", "$(Get-ControlStep 'history.boot');settings:", 'key:ctrl+n',
             "$(Get-ControlStep 'readout.pinghost');readoutmenu:", 'settings:')
$longTourSteps = "$tourSteps;select:$PID;wait:400;" + (@($detailTabs | ForEach-Object { "$(Get-ControlStep "details.$_");wait:900" }) -join ';') + ';' +
                 (@($dialogs | ForEach-Object { "$_;wait:500;key:esc;wait:200" }) -join ';') + ';readoutmenu:;readout:;wait:300;traymenu:;wait:300;state:'

# Starts a copy that makes the tour off screen and leaves a picture of the last page. (The long one is
# made in a sandbox: one of its dialogs is about something registered with Windows.)
function Start-Tour([string]$Name, [string[]]$Switches, $LimitedJob = $null, [switch]$Long) {
    $picture = Join-Path $script:Suite.OutDir "$Name.png"; $log = Join-Path $script:Suite.OutDir "$Name.log"
    Remove-Item -LiteralPath $picture, $log -ErrorAction SilentlyContinue
    $steps = if ($Long) { $longTourSteps } else { $tourSteps }
    $box = if ($Long) { New-Sandbox @('trayIcon=0') } else { $null }
    $all = @('--screenshot', $picture, '--delay', '3000', '--do', $steps, '--log', $log) + $pictureRun + $Switches
    # A copy that fails leaves a line about it where its settings are: code, and where in the program.
    $note = if ($box) { '' } else { Join-Path $script:Suite.Profile 'Roaming\Task Warden\last-crash.txt' }
    if ($note) { Remove-Item -LiteralPath $note -ErrorAction SilentlyContinue }
    $copy = Start-App $all -Sandbox $box -LimitedJob $LimitedJob
    return @{ Copy = $copy; Picture = $picture; Log = $log; Note = $note; Long = [bool]$Long; Clock = [Diagnostics.Stopwatch]::StartNew() }
}
# What was wrong with a tour: nothing, or what did not happen. (That includes the steps that found
# nothing, so they need no check of their own at the end of the section.)
function Get-TourProblem($Tour, [int]$WaitSeconds = 90) {
    Set-StepsJudged $Tour.Log
    $left = [math]::Max(1, [int](1000 * ($WaitSeconds - $Tour.Clock.Elapsed.TotalSeconds)))
    if (-not $Tour.Copy.WaitForExit($left)) { Stop-Owned $Tour.Copy; return "not done after $WaitSeconds s" }
    if ($Tour.Copy.ExitCode -ne 0) {
        $lost = @(Get-FailedSteps $Tour.Log)
        $said = @(Get-LogLines $Tour.Log '^NO PICTURE')
        $note = if ($Tour.Note -and (Test-Path -LiteralPath $Tour.Note)) { " (its note: $("$(Get-Content -LiteralPath $Tour.Note -Raw -Encoding Unicode)".Trim()))" } else { '' }
        return ('exit code 0x{0:X}{1}{2}{3}' -f $Tour.Copy.ExitCode, $note, $(if ($lost.Count) { "; steps that found nothing: $($lost -join '; ')" } else { '' }), $(if ($said.Count) { "; $($said[-1])" } else { '' }))
    }
    $seen = @(Get-LogLines $Tour.Log '^state: ' | ForEach-Object { if ($_ -match 'page=(\w+)') { $Matches[1] } })
    $missed = @($tourPages | Where-Object { $seen -notcontains $_ })
    if ($missed.Count) { return "pages it did not show: $($missed -join ', ')" }
    if ($Tour.Long) {   # the menu of the notification area icon: four choices and a line between them, left as they were
        $tray = Get-Entry @(Get-LogLines $Tour.Log '^traymenu: ') 0
        if ($tray -notmatch 'items=5 onTop=0 paused=0') { return "the menu of the notification area icon: '$tray'" }
    }
    if (-not (Test-Picture $Tour.Picture)) { return 'no picture, or an empty one' }
    return ''
}

# ---------------------------------------------------------------- every optional library damaged in turn
$tests['faults'] = {
    # The libraries are those the program really loads on demand, read from its file. Without three of
    # them there is no window at all: that is what "exhaust" looks at.
    $foundation = @('user32.dll', 'gdi32.dll', 'advapi32.dll')
    $optional = @((Get-ProgramImports $app).Delayed | Where-Object { $foundation -notcontains $_ } | ForEach-Object { $_ -replace '\.dll$', '' })
    Add-Result 'test setup: the program has optional libraries, and they are known' ($optional.Count -ge 10) ($optional -join ', ')
    $cases = @(
        foreach ($library in $optional) { @{ name = "without $library.dll"; id = "fault_$library"; switches = @('--debug-fail', "dll:$library") } }
        # (Where every optional library is blocked, code that uses one without asking for it ends the
        # copy: that is a failure here. In essentials-only mode it is written down instead, and looked
        # at after the section.)
        @{ name = 'without any optional library'; id = 'fault_all'; switches = @('--debug-fail', 'dll:*'); long = $true }
        @{ name = 'without any optional library and without GDI objects'; id = 'fault_all_gdi'; switches = @('--debug-fail', 'dll:*,gdi,edit,menu') }
        @{ name = 'recovery rung 1 (essentials only)'; id = 'fault_rung1'; switches = @('--recover', '1'); long = $true }
        @{ name = 'recovery rung 2 (essentials, safe graphics)'; id = 'fault_rung2'; switches = @('--recover', '2') }
    )
    $tours = New-Object System.Collections.ArrayList
    foreach ($case in $cases) {
        $null = Wait-Until { @($tours | Where-Object { -not $_.Copy.HasExited }).Count -lt 6 } 120   # (six at a time)
        $long = $case.ContainsKey('long')
        $tour = Start-Tour $case.id $case.switches -Long:$long
        $tour.Check = "$($case.name): it shows every page$(if ($long) { ', every tab of the details, its dialogs and menus' })"
        $null = $tours.Add($tour)
    }
    foreach ($tour in $tours) {
        $problem = Get-TourProblem $tour
        Add-Result $tour.Check ($problem -eq '') $problem
    }

    # The command line tool. It writes down what it used of Windows' libraries ("--dll-report"); with
    # "--no-optional-dlls" it is told, as the window is after a crash, that none of those it can do without
    # is there. Either way a command ends with one of its own exit codes, and calls into no library that it
    # has not asked about first.
    $box = New-Sandbox
    $commands = @(@('version'), @('ps'), @('tree'), @('info', "$PID"), @('sys'), @('ports'), @('services'), @('startup'),
                  @('modules', "$PID"), @('env', "$PID"), @('handles', "$PID"), @('taskbar'), @('history', 'list'), @('mothers'),
                  @('history', 'boot', 'status'), @('ancestry', "$PID"))
    foreach ($without in $false, $true) {
        $wrong = @(); $number = 0
        foreach ($command in $commands) {
            $number++
            $report = Join-Path $script:Suite.Profile "dlls-$(if ($without) { 'none' } else { 'all' })-$number.txt"
            Remove-Item -LiteralPath $report -ErrorAction SilentlyContinue
            $arguments = $command + @('--dll-report', $report) + $(if ($without) { @('--no-optional-dlls') } else { @() })
            $said = Invoke-Tw $arguments -Sandbox $box -TimeoutSeconds 90
            $noted = @(Get-LogLines $report)
            $unasked = @($noted | ForEach-Object { if ($_ -match 'used without asking: (\S+)') { $Matches[1] } } | Sort-Object -Unique)
            if ($said.TimedOut) { $wrong += "tw $($command -join ' '): not done after 90 s" }
            elseif ($said.Code -lt 0 -or $said.Code -gt 3) { $wrong += ('tw {0}: exit code 0x{1:X}' -f ($command -join ' '), $said.Code) }
            elseif ((Get-Entry $noted 0) -ne 'dll report') { $wrong += "tw $($command -join ' '): it wrote no report" }
            elseif ($unasked.Count) { $wrong += "tw $($command -join ' '): used without asking: $($unasked -join ', ')" }
        }
        $how = if ($without) { 'without any optional library' } else { 'with every library' }
        Add-Result "the command line tool, $($how): $($commands.Count) commands end properly and use no library without asking" ($wrong.Count -eq 0) ($wrong -join '; ')
    }
}

# ---------------------------------------------------------------- our handle quota really used up
# Draws a page while the handles are gone, and reports how many the copy held at most: that says
# whether they were gone. (Windows gives a process 10,000 of each kind, unless told otherwise.)
function Test-Exhausted([string]$Check, [string]$Name, [ValidateSet('GDI', 'USER')][string]$Kind, [string[]]$Switches) {
    $picture = Join-Path $script:Suite.OutDir "$Name.png"
    Remove-Item -LiteralPath $picture -ErrorAction SilentlyContinue
    $copy = Start-App (@('--screenshot', $picture, '--delay', '4000') + $pictureRun + $Switches)
    $most = 0
    $watchClock = [Diagnostics.Stopwatch]::StartNew()
    while (-not $copy.WaitForExit(200) -and $watchClock.Elapsed.TotalSeconds -lt 60) {
        $held = if ($Kind -eq 'GDI') { $Win::DrawingObjects($copy) } else { $Win::WindowObjects($copy) }
        $most = [math]::Max($most, $held)
    }
    if (-not $copy.HasExited) { Stop-Owned $copy; Add-Result $Check $false 'not done after a minute'; return }
    $told = 'exit code 0x{0:X}, {1} {2} handles held at most' -f $copy.ExitCode, $most, $Kind
    Add-Result $Check ($copy.ExitCode -eq 0 -and (Test-Picture $picture) -and $most -ge 5000) $told
}
$tests['exhaust'] = {
    Test-Exhausted 'GDI handles run out while running: it still draws (safe graphics)' 'exhaust_gdi' GDI @('--debug-exhaust', 'gdi', '--mode', 'tree')
    Test-Exhausted 'GDI handles gone before the window exists: it still draws' 'exhaust_gdi_early' GDI @('--debug-exhaust', 'gdi:early', '--page', 'Performance')
    $typing = 'wait:2500;key:ctrl+f;char:svch;wait:900;select:explorer.exe;wait:300;key:apps;wait:700'
    Test-Exhausted 'USER handles run out while running: own text input and own menu' 'exhaust_user' USER @('--debug-exhaust', 'user', '--do', $typing)

    # No window can be made at all, or the libraries windows are made with are "missing": the program
    # has to come up as the rescue console, and say why.
    $cases = @(
        @{ name = 'USER handles gone before the window exists'; switches = @('--debug-exhaust', 'user:early'); why = '\bwindow\b' }
        @{ name = 'windowing libraries unavailable'; switches = @('--debug-fail', 'core'); why = 'librar' }
    )
    foreach ($case in $cases) {
        $check = "$($case.name): it goes on as the rescue console, and says why"
        $copy = Start-App (@('--no-recover', '--new-instance', '--instance-name', "exhaust$PID") + $case.switches)
        Start-Sleep -Seconds 4
        if ($copy.HasExited) { Add-Result $check $false ('it ended with code 0x{0:X}' -f $copy.ExitCode); continue }
        $screen = Read-Console $copy 'wait:200' 'rescue-exhaust'
        $reason = (Get-Entry @($screen -split '\r?\n') 1).Trim()   # the line under the title
        $works = $screen -match 'Task Warden rescue console' -and (Get-ListedCount $screen) -ge 10
        Add-Result $check ($works -and $reason -match $case.why) $reason
        $null = Read-Console $copy 'Q' 'rescue-exhaust'
        $gone = $copy.WaitForExit(5000)
        Add-Result 'and quits cleanly on Q' ($gone -and $copy.ExitCode -eq 0) $(if ($gone) { 'exit code 0x{0:X}' -f $copy.ExitCode } else { 'still running after 5 seconds' })
    }
}

# ---------------------------------------------------------------- a hard limit on what may be allocated
# The picture of a tour is drawn into memory the copy takes with its first frame and keeps, as a window on
# screen keeps its frame buffer (3 MB at this size): so a limit here is one for the program with its window.
$tests['memory'] = {
    # (The copy of this tour, with the picture it draws for the test, takes about 28 MB when it may have
    # more. 32 MB is the least it is promised to do everything with: at 28, with nothing to spare, a run
    # now and then ended inside a library of Windows that could not have memory.)
    foreach ($megabytes in 96, 48, 32) {
        # The copy is a member of a job that refuses it allocations beyond the limit. (That the job was
        # made, and that the copy is in it, is certain: Start-App fails otherwise.)
        $limited = New-Object TaskWardenTools.ProcessJob -ArgumentList $true, ([uint64]($megabytes * 1MB))
        try {
            $tour = Start-Tour "memory_$megabytes" @() $limited
            $problem = Get-TourProblem $tour
            $peak = $limited.PeakProcessMemory() / 1MB
            $held = $peak -gt 0 -and $peak -le $megabytes
            Add-Result "it shows every page with at most $megabytes MB of memory" ($problem -eq '' -and $held) ('{0:N1} MB at most. {1}' -f $peak, $problem)
        } finally { $limited.Dispose() }
    }
    # Less than it needs for every page at once. What is asked for then: it does not fail and does not
    # hang, says that memory is out, and shows what it can. (A page there was no memory for is no failure
    # here, nor is a picture that could not be made; an exit code of Windows' for a failure is.)
    # 24 MB is enough for it to start and too little for what follows. (With 22, less than it takes to
    # start, about one start in twenty ends at once with a fail-fast that leaves no note behind: see
    # "Known limits" in the README.)
    $megabytes = 24
    $limited = New-Object TaskWardenTools.ProcessJob -ArgumentList $true, ([uint64]($megabytes * 1MB))
    try {
        $tour = Start-Tour "memory_$megabytes" @() $limited
        $problem = Get-TourProblem $tour
        $peak = $limited.PeakProcessMemory() / 1MB
        $ended = $tour.Copy.HasExited -and $problem -notmatch '^not done'
        $failed = -not $ended -or $tour.Copy.ExitCode -lt 0   # (a failure code of Windows' has the top bit set)
        $said = @(Get-LogLines $tour.Log 'out of memory').Count -gt 0
        $shown = @(Get-LogLines $tour.Log '^state: ' | ForEach-Object { if ($_ -match 'page=(\w+)') { $Matches[1] } } | Select-Object -Unique)
        Add-Result "with $megabytes MB, less than all its pages need, it does not fail" (-not $failed -and $peak -gt 0 -and $peak -le $megabytes) ('{0:N1} MB at most. {1} pages shown. {2}' -f $peak, $shown.Count, $problem)
        Add-Result 'and says that Windows is out of memory' $said ''
    } finally { $limited.Dispose() }
}

# ---------------------------------------------------------------- one of the program's own threads caught in a loop
# The program runs in front of all others, which is right only while it sleeps most of the time. When a
# thread of its own takes a whole processor and does not come back from its work, all of it has to step
# back to where ordinary programs run (see steppedBack in src\core\resilience_resources.h). The step
# "spin:<ms>" makes such a thread, and "state:" says with back=1 that the program has stepped back.
$tests['busy'] = {
    $picture = Join-Path $script:Suite.OutDir 'busy.png'; $log = Join-Path $script:Suite.OutDir 'busy.log'
    Remove-Item -LiteralPath $picture, $log -ErrorAction SilentlyContinue
    $asked = 42   # times, a second apart, after the thread was started: it is in its loop for the first twelve, and the program stays back for half a minute at the most
    $steps = 'wait:3000;state:;spin:12000;' + 'wait:1000;state:;' * $asked
    $copy = Start-App (@('--screenshot', $picture, '--delay', '500', '--do', $steps, '--log', $log) + $pictureRun)
    if (-not $copy.WaitForExit(120000)) { Stop-Owned $copy; throw 'the copy was not done after two minutes: its window stopped answering' }
    $back = @(Get-LogLines $log '^state: ' | ForEach-Object { if ($_ -match '\bback=([01])\b') { $Matches[1] } })
    $told = "stepped back, a second apart: $($back -join ' ')"
    # (The window's own thread writes these lines: that they are all there says that it went on working.)
    Add-Result 'the window goes on answering while a thread of the program is caught in a loop' ($copy.ExitCode -eq 0 -and $back.Count -eq $asked + 1) "exit $($copy.ExitCode), $($back.Count) of $($asked + 1) answers"
    if ($back.Count -lt $asked + 1) { throw "there is nothing to go by: $told" }
    Add-Result 'within ten seconds the program has stepped back behind other programs' ($back[0] -eq '0' -and @($back[1..10]) -contains '1') $told
    Add-Result 'and has its place again when the loop is over' ($back[-1] -eq '0') $told
}

# ---------------------------------------------------------------- every core taken by high-priority work
# Milliseconds to the program's first frame, and to the first one with data, from where the program has
# the matter in its own hands. Before its first instruction Windows is loading it, at the priority every
# new program has: with every core taken by work of a higher priority that can take seconds, for any
# program, and nothing in the program can shorten it. So that time is told, and so is the time Windows
# takes to connect it to its window system; what is measured begins after both.
function Measure-Start([string]$Name, [int]$WindowWithin = 20) {
    $file = Join-Path $script:Suite.OutDir "$Name.txt"
    Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
    $copy = Start-App @('--instance-name', "cpu$PID", '--new-instance', '--no-activate', '--timing', $file)
    $null = Wait-MainWindow $copy $WindowWithin
    Start-Sleep -Seconds 5
    if (-not (Close-Owned $copy 20)) { throw 'the copy did not close when asked, so it left no times' }
    $text = @(Get-LogLines $file) -join "`n"
    if ($text -notmatch '(?m)^\s*([\d.]+)\s+program entry') { throw 'the copy left no time for its first instruction' }
    $entry = [double]$Matches[1]
    # The second thing only Windows can do: connect the new process to its window system, when the program
    # first asks for the windowing library. That is a question to the session's subsystem process, which asks
    # services in turn; starved, they answer late, whoever asks. What the program is measured by begins there.
    if ($text -notmatch '(?m)^\s*([\d.]+)\s+window system reached') { throw 'the copy left no time for reaching the window system' }
    $reached = [double]$Matches[1]
    # The third: the first question about the look of windows has Windows load its theming into the process,
    # which asks the theme service for its data. What the program did meanwhile is taken off that wait.
    if ($text -notmatch '(?m)^\s*([\d.]+)\s+theming reached') { throw 'the copy left no time for reaching the theme service' }
    $themed = [double]$Matches[1]
    $before = if ($text -match '(?m)^\s*([\d.]+)\s+sampling started') { [double]$Matches[1] } else { $reached }   # (the last mark before that question)
    $own = [math]::Max(0, $before - $reached)
    if ($text -notmatch '(?m)^\s*([\d.]+)\s+first frame on screen') { throw 'the copy left no time for its first frame' }
    $first = [double]$Matches[1] - $themed + $own
    if ($text -notmatch '(?m)^\s*([\d.]+)\s+first frame with data') { throw 'the copy left no time for its first data' }
    $data = [double]$Matches[1] - $themed + $own
    $closing = if ($text -match '(?m)^\s*([\d.]+)\s+shutdown: sampling stopped' ) { $from = [double]$Matches[1]; if ($text -match '(?m)^\s*([\d.]+)\s+shutdown: background work over') { [double]$Matches[1] - $from } else { -1 } } else { -1 }
    $frames = if ($text -match 'steady-state (frames: .*)') { $Matches[1] } else { '' }
    $told = 'Windows took {0:N0} ms to load it, {1:N0} ms to connect it to its window system and {2:N0} ms to its theme service; the program itself: window after {3:N0} ms, data after {4:N0} ms; closing took {5:N0} ms; {6}' -f $entry, ($reached - $entry), ($themed - $before), $first, $data, $closing, $frames
    return @{ Entry = $entry; Reached = $reached; Themed = $themed; First = $first; Data = $data; Closing = $closing; Told = $told }
}
$tests['cpu'] = {
    $calm = Measure-Start 'cpu_calm'
    Add-Note "without load: $($calm.Told)"
    # This script steps in front of the load it is about to make. Left at its ordinary priority it is
    # starved like everything else: its next line then runs when the load has ended, and what it starts
    # and measures after that has every core to itself. (The copy gets nothing of this: a program is
    # started at ordinary priority whatever its parent has.)
    $me = [Diagnostics.Process]::GetCurrentProcess()
    $usual = $me.PriorityClass
    try {
        $me.PriorityClass = [Diagnostics.ProcessPriorityClass]::High
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $burner = Start-Owned $victim @('burn', '--high', '--life', '20', '--tag', "cpu$PID") -Window Hidden
        Start-Sleep -Milliseconds 1500
        if ($burner.HasExited) { throw "the program that was to take every core ended at once, with code $($burner.ExitCode)" }
        if ($clock.Elapsed.TotalSeconds -gt 5) { throw "this script was starved by its own load: a pause of 1.5 seconds took it $([int]$clock.Elapsed.TotalSeconds)" }
        $used = $burner.TotalProcessorTime.TotalSeconds
        $clock.Restart()
        $starved = Measure-Start 'cpu_starved' 60   # (the load ends after 20 seconds: by then at the latest Windows has loaded the copy)
        $seconds = $clock.Elapsed.TotalSeconds
        $used = $burner.TotalProcessorTime.TotalSeconds - $used
        $ended = $burner.HasExited
        Stop-Owned $burner
    } finally { $me.PriorityClass = $usual }
    $share = $used / ($seconds * [Environment]::ProcessorCount)
    $told = '{0:P0} of the processors for {1:N1} seconds{2}' -f $share, $seconds, $(if ($ended) { '; it had ended before the copy was closed' } else { '' })
    Add-Result 'test setup: the other program had most of every core meanwhile' ($share -gt 0.5) $told
    # A person takes a second and a half for prompt. A machine that needs longer than that without any
    # load is measured against itself.
    $prompt = $starved.First -lt [math]::Max(1500, 3 * $calm.First) -and $starved.Data -lt [math]::Max(3000, 3 * $calm.Data)
    Add-Result 'what the program itself does to start, it does promptly while every core is taken by high-priority work' $prompt $starved.Told
    Add-Result 'and closes within three seconds when asked' ($starved.Closing -ge 0 -and $starved.Closing -lt 3000) ('{0:N0} ms' -f $starved.Closing)
}
