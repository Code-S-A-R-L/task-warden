# Measures how fast Task Warden starts: opens the real window a few times and prints the start-up
# timeline (--timing) of each run, plus working set, private bytes, threads and modules.
#   tools\dev\measure-startup.ps1 [-Runs 3] [-Hold 6] [-AppArgs '--page','Performance']
# (Not to be confused with the Startup page, which lists what starts when you sign in.)
#
# The copies are those of the test program: the one that is handed out writes no timeline. That the two
# take the same time to come up is measured from outside by tools\tests\shipped-tests.ps1 (group "start").
#
# Shows a window for about ten seconds per run, never activated. The copies have a profile of their
# own: what is measured is the built-in settings, whoever runs this.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [ValidateRange(1, 100)][int]$Runs = 3,
    [ValidateRange(1, 600)][int]$Hold = 6,   # seconds to keep each copy open before looking (steady-state frame statistics)
    [string[]]$AppArgs = @(),
    [switch]$Quiet                           # only the summary line per run
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
Assert-NotElevated 'measure-startup.ps1'

$incomplete = 0
try {
    Open-Suite -Name 'startup'
    $timing = Join-Path $script:Suite.Profile 'timing.txt'
    for ($i = 1; $i -le $Runs; $i++) {
        Remove-Item -LiteralPath $timing -ErrorAction SilentlyContinue
        Open-ProcessJob
        try {
            $copy = Start-App (@('--new-instance', '--no-activate', '--instance-name', "startup$PID", '--timing', $timing) + $AppArgs)
            $null = Wait-MainWindow $copy
            Start-Sleep -Seconds $Hold
            $copy.Refresh()
            $working = $copy.WorkingSet64 / 1MB; $private = $copy.PrivateMemorySize64 / 1MB; $threads = $copy.Threads.Count; $modules = $copy.Modules.Count
            $busyBefore = $copy.TotalProcessorTime.TotalMilliseconds
            $clock = [Diagnostics.Stopwatch]::StartNew()
            Start-Sleep -Seconds 4
            $copy.Refresh()
            $share = 100 * ($copy.TotalProcessorTime.TotalMilliseconds - $busyBefore) / $clock.Elapsed.TotalMilliseconds
            if (-not (Close-Owned $copy)) { Write-Warning 'the copy did not close when asked and was ended: there is no timeline for this run' }
        } finally { Close-ProcessJob }

        $lines = @(Get-LogLines $timing)
        if (-not $Quiet) { "--- run $i"; $lines }
        $marks = @{}
        foreach ($name in 'first frame on screen', 'first frame with data') {
            $found = @($lines | Where-Object { $_ -match "^\s*([\d.]+)\s+$name" })
            $marks[$name] = if ($found.Count -and $found[0] -match '^\s*([\d.]+)') { "$($Matches[1]) ms" } else { 'not recorded' }
        }
        if (@($marks.Values) -contains 'not recorded') { $incomplete++ }
        'run {0}: first frame {1}, with data {2} | working set {3:N1} MB, private {4:N1} MB, {5} threads, {6} modules, {7:N2}% of one core' -f $i, $marks['first frame on screen'],
            $marks['first frame with data'], $working, $private, $threads, $modules, $share
    }
} finally { Close-Suite }
if ($incomplete) { "$incomplete of $Runs runs left no complete timeline"; exit 1 }
exit 0
