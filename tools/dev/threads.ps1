# CPU use of each thread of a Task Warden copy over a few seconds, with the threads' names.
#   tools\dev\threads.ps1 [-Seconds 10] [-AppArgs '--page','Performance']     starts a copy, measures it, closes it
#   tools\dev\threads.ps1 -ProcessId 1234                                     looks at one that is running, and leaves it running
# The copy it starts shows a window, never activated, and has a profile of its own (built-in settings).
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [ValidateRange(1, 3600)][int]$Seconds = 10,
    [string[]]$AppArgs = @(),
    [int]$ProcessId = 0,
    [ValidateRange(0, 600)][int]$Settle = 6   # seconds before the measurement: start-up is not what is asked about
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
if (-not $ProcessId) { Assert-NotElevated 'threads.ps1' }

# Processor time a thread has used so far, in milliseconds; -1 when it has ended since the list was made.
function Get-ThreadTime($Thread) { try { return $Thread.TotalProcessorTime.TotalMilliseconds } catch { return -1 } }

try {
    Open-Suite -Name 'threads'
    Open-ProcessJob
    if ($ProcessId) { $target = Get-Process -Id $ProcessId }
    else {
        $target = Start-App (@('--new-instance', '--no-activate', '--instance-name', "threads$PID") + $AppArgs)
        $null = Wait-MainWindow $target
        Start-Sleep -Seconds $Settle
        $target.Refresh()
    }
    $before = @{}
    foreach ($thread in $target.Threads) { $before[$thread.Id] = Get-ThreadTime $thread }
    $allBefore = $target.TotalProcessorTime.TotalMilliseconds
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $Seconds
    $target.Refresh()
    $elapsed = $clock.Elapsed.TotalMilliseconds
    $rows = foreach ($thread in $target.Threads) {
        $spent = (Get-ThreadTime $thread) - $(if ($before.ContainsKey($thread.Id)) { $before[$thread.Id] } else { 0 })
        if ($spent -lt 0) { continue }   # it has ended
        [pscustomobject]@{
            Tid = $thread.Id; 'ms/s' = [math]::Round(1000 * $spent / $elapsed, 2); '% core' = [math]::Round(100 * $spent / $elapsed, 2)
            Name = [TaskWardenTools.Threads]::NameOf($thread.Id)
        }
    }
    $rows | Sort-Object 'ms/s' -Descending | Select-Object -First 12 | Format-Table -AutoSize | Out-String -Width 160
    'total: {0:N2}% of one core, {1} threads, private {2:N1} MB, working set {3:N1} MB' -f (100 * ($target.TotalProcessorTime.TotalMilliseconds - $allBefore) / $elapsed),
        $target.Threads.Count, ($target.PrivateMemorySize64 / 1MB), ($target.WorkingSet64 / 1MB)
    if (-not $ProcessId -and -not (Close-Owned $target)) { Write-Warning 'the copy did not close when asked and was ended' }
} finally { Close-Suite }
exit 0
