# Part of rescue-tests.ps1, which dot-sources it: crashes and the recovery ladder. Shows windows of
# test copies for a few seconds each, never activated, and one console.
#
# While a copy with recovery armed runs, a second process of the program watches it from outside
# (with --watch <n>) and starts the next copy, one rung down, when the first ends by a failure.
# What anybody ends on purpose is not a failure, and nothing is started for it.
Set-StrictMode -Version Latest
if (-not (Get-Command Invoke-Section -ErrorAction SilentlyContinue)) { throw 'this is a part of tools\tests\rescue-tests.ps1: run that' }

# The copies of the program itself in this section, without the watchers; and the watchers.
function Get-Copies([string]$Pattern = '') { return Get-OwnedProcesses $AppFile "^(?!.* --watch \d+).*$Pattern" }
function Get-Watchers { return Get-OwnedProcesses $AppFile ' --watch \d+\s*$' }

$crashes = @(
    @{ how = 'ui';       codes = @('C0000005');             what = 'an access violation on the window thread' }
    @{ how = 'thread';   codes = @('C0000005');             what = 'an access violation on a background thread' }
    @{ how = 'stack';    codes = @('C00000FD');             what = 'a stack overflow on the window thread' }
    @{ how = 'throw';    codes = @('E06D7363');             what = 'an exception nobody catches' }
    @{ how = 'fastfail'; codes = @('C0000409');             what = 'a fail-fast, which no handler inside the program sees' }
    @{ how = 'heap';     codes = @('C0000374', 'C0000409'); what = 'a corrupted heap, which ends the program without a handler seeing it' }
)
function Test-Crash($Crash) {
    $switches = @('--instance-name', "crash$PID", '--no-activate', '--debug-crash', "$($Crash.how):1500")
    $copy = Start-App $switches -Sandbox (New-Sandbox @('trayIcon=0'))
    if (-not $copy.WaitForExit(40000)) { throw 'the copy that was to crash is still running' }
    $ended = '{0:X8}' -f $copy.ExitCode
    Add-Result 'it ends with the code of that failure' ($Crash.codes -contains $ended) "0x$ended"
    $null = Wait-Until { @(Get-Copies '--recover 1\b').Count -gt 0 } 15
    $next = @(Get-Copies '--recover 1\b')
    if ($next.Count -ne 1) { throw "$($next.Count) new copies came up one rung down the ladder, instead of one" }
    $window = Wait-MainWindow $next[0].Process
    Start-Sleep -Milliseconds 1500
    $title = $Win::TitleOf($window)
    Add-Result 'a new copy is there, one rung down the ladder, with a window' (-not $next[0].Process.HasExited -and $title -like 'Task Warden*') "window '$title'"
    $running = @(Get-Copies).Count
    Add-Result 'and only one' ($running -eq 1) "$running copies running"
}
foreach ($crash in $crashes) {
    # (Made from text: a block that captured $crash here would see its last value when it runs.)
    $tests["crash-$($crash.how)"] = [scriptblock]::Create("Test-Crash (`$crashes | Where-Object { `$_.how -eq '$($crash.how)' })")
}

# A program that keeps failing must walk down the whole ladder and stop at the rescue console.
$tests['crash-ladder'] = {
    $null = Start-App @('--instance-name', "ladder$PID", '--no-activate', '--debug-crash-keep', 'ui:900') -Sandbox (New-Sandbox @('trayIcon=0'))
    if (-not (Wait-Until { @(Get-Copies '--recover 3\b').Count -gt 0 } 60 500)) { throw 'the copies that keep crashing never reached the last rung' }
    $bottom = @(Get-Copies '--recover 3\b')[0]
    Start-Sleep -Seconds 2
    $screen = Read-Console $bottom 'wait:200' 'rescue-ladder'
    $reason = (Get-Entry @($screen -split '\r?\n') 1).Trim()   # the line under the title
    Add-Result 'a copy that keeps crashing ends as the rescue console, and says why' ($screen -match 'Task Warden rescue console' -and $reason -match 'fail') $reason
    $running = @(Get-Copies).Count
    Add-Result 'it is the only copy left' ($running -eq 1) "$running copies running"
    $null = Read-Console $bottom 'Q' 'rescue-ladder'
    $quit = $bottom.Process.WaitForExit(5000)
    Add-Result 'and quits on Q, for good' ($quit -and -not (Wait-Until { @(Get-Copies).Count -gt 0 } 3))
}

# What is ended on purpose stays ended: by somebody else's tool, and by its own close button.
# Starts a copy and returns it with its watcher, once both are up.
function Start-Watched($Sandbox, [string]$Name) {
    $copy = Start-App @('--instance-name', "$Name$PID", '--no-activate') -Sandbox $Sandbox
    $null = Wait-MainWindow $copy
    if (-not (Wait-Until { @(Get-Watchers).Count -gt 0 } 10)) { throw 'no watcher came up beside the copy' }
    Start-Sleep -Seconds 1
    return @{ Copy = $copy; Watchers = @(Get-Watchers) }
}
# Does a copy of the program, or a watcher, come up (or stay) within some seconds?
function Test-AnyLeft { return Wait-Until { @(Get-OwnedProcesses $AppFile).Count -gt 0 } 4 }
$tests['crash-ended'] = {
    $run = Start-Watched (New-Sandbox @('trayIcon=0')) 'ended'
    $one = $run.Watchers.Count -eq 1 -and $run.Watchers[0].ParentId -eq $run.Copy.Id
    Add-Result 'while a copy runs, one watcher does, which that copy started' $one "$($run.Watchers.Count) watchers"
    $watcher = $run.Watchers[0].Process
    $run.Copy.Kill()   # (what Stop-Process does: the process ends with code -1)
    $null = $run.Copy.WaitForExit(5000)
    $told = 'the copy ended with code 0x{0:X}' -f $run.Copy.ExitCode
    Add-Result 'ended from outside, the way Stop-Process does it: the watcher ends by itself' ($watcher.WaitForExit(10000) -and $watcher.ExitCode -eq 0) $told
    Add-Result 'and no new copy comes' (-not (Test-AnyLeft))

    $box = New-Sandbox
    $run = Start-Watched $box 'closed'
    $watcher = $run.Watchers[0].Process
    $closed = Close-Owned $run.Copy
    Add-Result 'closed by its own button it ends with exit code 0' ($closed -and $run.Copy.ExitCode -eq 0) ('0x{0:X}' -f $run.Copy.ExitCode)
    $written = (Test-Path -LiteralPath $box.SettingsFile) -and (Get-Item -LiteralPath $box.SettingsFile).Length -gt 0
    Add-Result 'with its settings written before it was gone' $written
    Add-Result 'the watcher ends too, and no new copy comes' ($watcher.WaitForExit(10000) -and -not (Test-AnyLeft))
}
