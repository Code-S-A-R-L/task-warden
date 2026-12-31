# Runs the parts of the test suites that need administrator rights, in one go, and shows what they
# print as it comes; it is also kept in build\tests\out\elevated-tests.txt.
#
# Started from an ordinary prompt it asks Windows for administrator rights once (one prompt). Nothing
# is installed or registered: the trace sessions it starts are stopped again within seconds, and the
# programs it starts are ended with it. Every suite has a time limit, and is ended with everything it
# started when it exceeds it, so nothing with administrator rights is left behind out of sight.
#
# Before it asks, it makes a scratch folder in %TEMP% with a link in it: one that was made without
# administrator rights, for the test that a copy with them does not follow it (security-tests.ps1,
# group "junctions"). From a prompt that has the rights already there is no such link, and that test is
# skipped. The folder is removed at the end.
#
#   .\tools\tests\elevated-tests.ps1
# Exit code: 0 when every suite passed, 1 when one failed, 2 when administrator rights were declined.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([switch]$FailOnSkip,
      [switch]$Inside, [string]$LinkFolder = '')   # these two are given by this script to the copy of itself that has the rights
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')

$suites = @(
    @{ file = 'history-tests.ps1';     switches = @('-Elevated'); minutes = 10 }
    @{ file = 'security-tests.ps1';    switches = @('-Elevated') + @(if ($LinkFolder) { '-LinkFolder', $LinkFolder }); minutes = 10 }
    @{ file = 'elevated-selftest.ps1'; switches = @();            minutes = 10 }
)

# The scratch folder: "target", and "link", which leads to it.
function New-LinkFolder {
    $folder = Join-Path ([IO.Path]::GetTempPath()) "TaskWarden-links-$([Guid]::NewGuid().ToString('N'))"
    $null = New-Item -ItemType Directory -Path (Join-Path $folder 'target')
    $null = New-Item -ItemType Junction -Path (Join-Path $folder 'link') -Value (Join-Path $folder 'target')
    return $folder
}
# Folder by folder, and nothing recursively: a link is removed, never what it leads to. What is not
# empty is left, and named.
function Remove-LinkFolder([string]$Folder) {
    foreach ($place in (Join-Path $Folder 'link'), (Join-Path $Folder 'target'), $Folder) {
        try { if (Test-Path -LiteralPath $place) { [IO.Directory]::Delete($place, $false) } } catch { [Console]::Error.WriteLine("This could not be removed: $place") }
    }
}
$folder = Join-Path $script:RepositoryRoot 'build\tests\out'
$report = Join-Path $folder 'elevated-tests.txt'
$null = New-Item -ItemType Directory -Force $folder
$utf8 = New-Object System.Text.UTF8Encoding $false

if (-not $script:IsAdministrator) {
    if ($Inside) { throw 'Windows started this without administrator rights although they were asked for.' }   # (not asked for again and again)
    Remove-Item -LiteralPath $report -ErrorAction SilentlyContinue
    $links = New-LinkFolder
    $reader = $null
    try {
        $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-Inside', '-LinkFolder', $links)
        if ($FailOnSkip) { $arguments += '-FailOnSkip' }
        try { $run = Start-Process -FilePath (Get-WindowsPowerShell) -Verb RunAs -PassThru -WindowStyle Hidden -ArgumentList (Join-Arguments $arguments) }
        catch { 'Administrator rights were declined; the elevated tests were not run.'; exit 2 }

        # What is in the report so far, as it grows.
        $minutes = 5
        foreach ($entry in $suites) { $minutes += $entry.minutes }
        $clock = [Diagnostics.Stopwatch]::StartNew()
        for (;;) {
            $done = $run.HasExited   # (asked before reading, so that nothing written before the end is missed)
            if (-not $reader -and (Test-Path -LiteralPath $report)) {
                $stream = [IO.File]::Open($report, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
                $reader = New-Object System.IO.StreamReader $stream, $utf8
            }
            if ($reader) { while ($null -ne ($line = $reader.ReadLine())) { $line } }
            if ($done) { break }
            if ($clock.Elapsed.TotalMinutes -gt $minutes) {
                "The elevated run (process $($run.Id)) is not done after $minutes minutes, though it ends its suites earlier than that."
                "This prompt may not end it: use an administrator's Task Manager."
                exit 1
            }
            Start-Sleep -Milliseconds 300
        }
    } finally {
        if ($reader) { $reader.Dispose() }
        Remove-LinkFolder $links
    }
    if (-not (Test-Path -LiteralPath $report)) { "The elevated run left no report (exit code $($run.ExitCode))."; exit 1 }
    exit $run.ExitCode
}

# ---------------------------------------------------------------- with administrator rights
$writer = New-Object System.IO.StreamWriter ([IO.File]::Open($report, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)), $utf8
$writer.AutoFlush = $true
$failed = 0
try {
    $tell = { param($line) $writer.WriteLine($line); $line }   # into the report, and onto the screen of whoever ran this from an elevated prompt
    foreach ($entry in $suites) {
        $switches = @($entry.switches)
        if ($FailOnSkip) { $switches += '-FailOnSkip' }
        & $tell ''
        & $tell "===== $($entry.file) $($switches -join ' ')"
        $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $entry.file)) + $switches
        try {
            Invoke-StreamedProgram -Program (Get-WindowsPowerShell) -Arguments $arguments -TimeoutSeconds (60 * $entry.minutes) -OnLine $tell
            if ($script:StreamedCode -eq -1) { $failed++; & $tell "FAIL  $($entry.file) was not done after $($entry.minutes) minutes and was ended" }
            elseif ($script:StreamedCode -ne 0) { $failed++ }
        } catch {
            $failed++
            & $tell "FAIL  $($entry.file) could not be run  ($(Format-Failure $_))"
        }
    }
    & $tell ''
    & $tell "===== elevated tests: $($suites.Count) suites, $failed failed"
} finally { $writer.Dispose() }
exit [int]($failed -ne 0)
