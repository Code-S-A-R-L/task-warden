# Tests the two programs that are handed out from outside, as their user has them.
#
# The other suites drive taskwarden-test.exe and tw-test.exe, which are made of the same object files with
# src\hooks in addition: a sandbox, scripts, failures made on purpose. This one looks at what that leaves
# open: that taskwarden.exe and tw.exe know nothing of it and say so, and how quickly they come up and come
# to the front, by a clock outside the program. (security-tests.ps1 and the "console" and "kill" parts of
# rescue-tests.ps1 work with these files as well.)
#
#   .\tools\tests\shipped-tests.ps1
#   .\tools\tests\shipped-tests.ps1 -Only start    switches | start | summon
#
# Nothing is installed or registered, and settings and history are those of a profile of this run. Windows
# show for a second each; those of "summon" come to the front, and a message of "switches" may. What was in
# front before gets the front back. While a copy of your own is running "summon" is skipped: it is the one
# that would be called.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'shipped-tests.ps1'

$refusedCode = 2   # kNotDone in src\app\main.cpp, Exit::Usage in src\cli\cli.h: nothing was done
$tests = @{}

# ---------------------------------------------------------------- what only the test programs know
# The names in a table of src\hooks, as res\test_switches.cmake reads them.
function Get-TestSwitches {
    $table = [IO.File]::ReadAllText((Join-Path $script:RepositoryRoot 'src\hooks\app_switches.cpp'))
    foreach ($match in [regex]::Matches($table, '\{\s*L"(--[a-z-]+)"')) { $match.Groups[1].Value }
}
$tests['switches'] = {
    $switches = @(Get-TestSwitches)
    if ($switches.Count -lt 20) { throw "src\hooks\app_switches.cpp was not understood: it seems to have $($switches.Count) switches" }
    # Each behind a command that changes nothing should it be carried out after all, and that has no window: an
    # unknown switch is then reported to whoever started the program, and not shown.
    $taken = @(foreach ($name in $switches) {
            $copy = Start-ShippedApp @('--taskmgr-only', '--machine-only', '--taskmgr', 'keep', $name) -Window Hidden
            $ended = $copy.WaitForExit(20000)
            Stop-Owned $copy
            if (-not $ended -or $copy.ExitCode -ne $refusedCode) { "$name ($(if ($ended) { "exit $($copy.ExitCode)" } else { 'it did not end' }))" }
        })
    $told = if ($taken.Count) { $taken -join ', ' } else { "$($switches.Count) switches" }
    Add-Result "$ShippedAppFile knows none of the switches of the test program, and does nothing when it is given one" ($taken.Count -eq 0) $told
    $plain = Start-ShippedApp @('--taskmgr-only', '--machine-only', '--taskmgr', 'keep') -Window Hidden
    Add-Result 'while the same command without one is carried out' ($plain.WaitForExit(20000) -and $plain.ExitCode -eq 0)

    # To a person it says so in a message.
    $copy = Start-ShippedApp @('--new-instance', '--no-activate', '--do', 'wait:1000')
    $dialogClass = '#32770'   # (what Windows calls the window of a message)
    $shown = Wait-Until { $Win::IsWindowVisible($Win::FindOfClass($copy.Id, $dialogClass)) } 15 50
    $box = $Win::FindOfClass($copy.Id, $dialogClass)
    $own = $Win::FindOfClass($copy.Id, $AppWindowClass)
    Add-Result 'started by a person it says so in a message, and shows no window of its own' ($shown -and $own -eq $NoWindow) "'$($Win::TitleOf($box))'"
    if ($box -ne $NoWindow) { $null = $Win::PostMessage($box, $Win::WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }
    Add-Result 'and ends with the code for that when the message is closed' ($copy.WaitForExit(5000) -and $copy.ExitCode -eq $refusedCode)

    $unwanted = Join-Path $script:Suite.Profile 'unwanted'   # a folder nobody makes, unless the option is obeyed
    $said = Invoke-Tw @('history', 'boot', 'status', '--sandbox', $unwanted)
    $refused = $said.Code -eq $refusedCode -and $said.Errors -match "unknown option '--sandbox'" -and -not $said.Text.Trim() -and -not (Test-Path -LiteralPath $unwanted)
    Add-Result "$ShippedToolFile knows no sandbox" $refused "exit $($said.Code): $((Get-Entry @($said.Errors -split '\r?\n') 0))"
}

# ---------------------------------------------------------------- how long it takes to come up
# Milliseconds from the start of the program to its window on the screen, by this script's clock. (Windows
# loading the program and a virus scanner reading it are in it, as they are for its user.)
function Measure-Start([string]$Program, [string[]]$More = @()) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $copy = Start-ShippedApp (@('--new-instance', '--no-activate') + $More) -Program $Program
    while ($Win::MainWindow($copy.Id) -eq $NoWindow) {
        if ($copy.HasExited) { throw ('the program ended with code 0x{0:X} before it had shown a window' -f $copy.ExitCode) }
        if ($clock.Elapsed.TotalSeconds -gt 20) { throw 'the program showed no window within 20 seconds' }
        [Threading.Thread]::Sleep(1)
    }
    $took = $clock.Elapsed.TotalMilliseconds
    $script:LastTitle = $Win::TitleOf($Win::MainWindow($copy.Id))
    Start-Sleep -Milliseconds 700   # (time to have a picture and data: a copy that failed on the way there would have ended)
    if (-not (Close-Owned $copy) -or $copy.ExitCode -ne 0) { throw ('asked to close, the program ended with code 0x{0:X}' -f $copy.ExitCode) }
    return $took
}
function Get-Median([double[]]$Values) { return @($Values | Sort-Object)[[math]::Floor($Values.Count / 2)] }
$tests['start'] = {
    $runs = 7
    $programs = @(
        @{ path = Get-BuiltProgram $ShippedAppFile; more = @(); times = @(); title = '' }
        @{ path = Get-BuiltProgram $AppFile; more = @('--instance-name', "start$PID"); times = @(); title = '' }
    )
    foreach ($round in 0..$runs) {   # (in turn, so that whatever else this machine does meets both; the first time of each only warms up)
        foreach ($program in $programs) {
            $took = Measure-Start $program.path $program.more
            $program.title = $script:LastTitle
            if ($round) { $program.times += $took }
        }
    }
    $shipped, $test = $programs
    $median = Get-Median $shipped.times; $testMedian = Get-Median $test.times
    $told = "$([math]::Round($median)) ms in the middle of $runs starts ($(@($shipped.times | ForEach-Object { [math]::Round($_) }) -join ', '))"
    Add-Result 'its window is there within a second' ($median -lt 1000) $told
    # The other suites time the test program, from the inside. This is why that says something about this one.
    $apart = [math]::Abs($testMedian - $median)
    Add-Result 'and the test program takes no less and no more, but for what two measurements differ by' ($apart -le [math]::Max(100, 0.4 * $median)) "$([math]::Round($testMedian)) ms"
    $marked = $shipped.title -like 'Task Warden*' -and $shipped.title -notmatch 'test' -and $test.title -match '\[test\]'
    Add-Result 'the windows of the two can be told apart by their titles' $marked "'$($shipped.title)' and '$($test.title)'"
}

# ---------------------------------------------------------------- how long it takes to come to the front
$script:FrontBefore = $NoWindow
# Milliseconds from the start of a copy that calls for the task manager until its window is in front, or that
# of the copy that is running already.
function Measure-Summon($Running = $null) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $copy = Start-ShippedApp @('--summon')
    $wanted = if ($Running) { $Running.Id } else { $copy.Id }
    while ($Win::OwnerOf($Win::GetForegroundWindow()) -ne $wanted) {
        if ($clock.Elapsed.TotalSeconds -gt 10) { throw "it was not in front after ten seconds, but a window of class '$($Win::ClassOf($Win::GetForegroundWindow()))'" }
        [Threading.Thread]::Sleep(1)
    }
    return @{ Took = $clock.Elapsed.TotalMilliseconds; Copy = $copy }
}
# Uses the window of that copy as its user would, with a key that does nothing. Until its window has been used,
# Task Warden takes the front back from whatever comes in front of it (a game that grabs the screen again), and
# takes a second call within seconds for a cry for help, which it answers with its rescue screen.
function Use-Window($Copy) {
    if (-not (Wait-Until { $Win::OwnerOf($Win::GetForegroundWindow()) -eq $Copy.Id } 5 50)) { throw 'the copy that was called for is not in front' }
    $Win::PressUnassignedKey()
    Start-Sleep -Milliseconds 200
}
$tests['summon'] = {
    if (Test-UserCopyRuns) {
        Add-Skip 'called for, it is in front at once' 'a copy of Task Warden is running in this session, and is the one that would come to the front'
        return
    }
    $script:FrontBefore = $Win::GetForegroundWindow()
    $first = Measure-Summon
    Add-Result 'started the way Ctrl+Shift+Esc starts it, its window is in front within a second and a half' ($first.Took -lt 1500) "$([math]::Round($first.Took)) ms"
    Use-Window $first.Copy

    # Another program comes to the front, and the running copy is called for: three times.
    $other = Start-Owned $victim @('hang', '--after', '90000', '--life', '40', '--tag', "su$PID") -Window Hidden
    $otherWindow = Wait-MainWindow $other 8
    $times = @(foreach ($round in 1..3) {
            $inFront = Wait-Until { $Win::GetForegroundWindow() -eq $otherWindow -or $Win::ActivateOwn($otherWindow) } 3
            if (-not $inFront) { throw 'Windows did not let the test window come to the front' }
            Start-Sleep -Milliseconds 700
            # (The other window has to be in front still: a copy whose window has been used leaves it there,
            # and coming to the front from behind it is what is timed.)
            $front = $Win::GetForegroundWindow()
            if ($front -ne $otherWindow) {
                $owner = $Win::OwnerOf($front)
                $whose = if ($owner -eq $first.Copy.Id) { 'the copy under test itself' } else { "process $owner ($((Get-Process -Id $owner -ErrorAction SilentlyContinue).ProcessName))" }
                throw "the test window did not stay in front in round ${round}: a window of class '$($Win::ClassOf($front))' took its place, of $whose"
            }
            $call = Measure-Summon $first.Copy
            if (-not $call.Copy.WaitForExit(5000) -or $call.Copy.ExitCode -ne 0) { throw 'the copy that called for the running one did not end' }
            Use-Window $first.Copy
            $call.Took
        })
    $worst = ($times | Measure-Object -Maximum).Maximum
    Add-Result 'called for while it runs behind another program, it is in front within a second each time' ($worst -lt 1000) "$(@($times | ForEach-Object { [math]::Round($_) }) -join ', ') ms"
    $running = @(Get-OwnedProcesses $ShippedAppFile '--summon')
    Add-Result 'it is the copy that was running all the time, and the only one' ($running.Count -eq 1 -and $running[0].Id -eq $first.Copy.Id) "$($running.Count) copies running"
    Add-Result 'it closes when asked, with exit code 0' ((Close-Owned $first.Copy) -and $first.Copy.ExitCode -eq 0) ('0x{0:X}' -f $first.Copy.ExitCode)
}
# What was in front before gets the front back.
$giveBack = {
    $front = $script:FrontBefore
    if ($front -ne $NoWindow -and $Win::IsWindow($front) -and $Win::GetForegroundWindow() -ne $front) { $null = $Win::Activate($front) }
}

$titles = [ordered]@{
    switches = 'what only the test programs know'
    start    = 'how long it takes to come up'
    summon   = 'how long it takes to come to the front'
}

$code = 1
try {
    $known = @($titles.Keys)
    $chosen = @(Select-Groups $Only $known $known)
    Open-Suite -Name 'shipped' -OutDir $OutDir
    $victim = Build-Helper 'victim'
    foreach ($group in $known) { if ($chosen -contains $group) { Invoke-Section $titles[$group] $tests[$group] -Cleanup $giveBack } }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
