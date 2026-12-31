# Runs the test suites one after the other and says at the end how each of them went.
#   .\tools\tests\run-all-tests.ps1              everything that does not take over the screen and needs no rights.
#                                                Windows of test copies show now and then, never activated but for
#                                                those that stand in for Task Manager; about 20 minutes.
#   .\tools\tests\run-all-tests.ps1 -Screen      also the parts that fill the screen for some seconds at a time
#   .\tools\tests\run-all-tests.ps1 -Elevated    also the parts that need administrator rights (Windows asks once)
#   .\tools\tests\run-all-tests.ps1 -Only core,security
#   .\tools\tests\run-all-tests.ps1 -List        runs nothing: what every script under tools\ is for
# Exit code: 0 when every suite passed, 1 otherwise. With -FailOnSkip a check that was skipped counts as well.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [switch]$Screen, [switch]$Elevated, [switch]$FailOnSkip, [switch]$List)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')

if ($List) {
    # (Each script says in its first line what it is for; tools\README.md has the same with more to it.)
    $library = '^(testlib|run-program|msvc-env|console-drive|rescue-tests\.\w+)\.ps1$'   # used by the others, not run by themselves
    $folders = [ordered]@{ tests = 'Test suites'; dev = 'For working on the program'; gen = 'Making checked-in files' }
    foreach ($folder in $folders.Keys) {
        ''
        "$($folders[$folder]) (tools\$folder)"
        $scripts = @(Get-ChildItem -LiteralPath (Join-Path $script:ToolsFolder $folder) -Filter '*.ps1' -File | Sort-Object Name)
        foreach ($file in @($scripts | Where-Object { $_.Name -notmatch $library }) + @($scripts | Where-Object { $_.Name -match $library })) {
            $about = (Get-Content -LiteralPath $file.FullName -TotalCount 1) -replace '^#\s*', ''
            '  {0,-28} {1}' -f $file.Name, $about
        }
    }
    exit 0
}

Assert-NotElevated 'run-all-tests.ps1'
$suites = @(
    @{ name = 'core';      minutes = 45; switches = @() }   # (the first run compiles everything)
    @{ name = 'shipped';   minutes = 10; switches = @() }
    @{ name = 'install';   minutes = 15; switches = @() }
    @{ name = 'history';   minutes = 15; switches = @() }
    @{ name = 'readout';   minutes = 10; switches = $(if ($Screen) { @('-FullScreen') } else { @() }) }
    @{ name = 'security';  minutes = 15; switches = @() }
    @{ name = 'rescue';    minutes = 30; switches = @() }
    @{ name = 'ui';        minutes = 10; switches = @() }
    @{ name = 'present';   minutes = 15; switches = @() }
)
if ($Screen) { $suites += @{ name = 'rescue-screen'; file = 'rescue-tests.ps1'; minutes = 15; switches = @('-Only', 'summon,exclusive,rescue') } }
if ($Elevated) { $suites += @{ name = 'elevated'; minutes = 30; switches = @() } }

$names = @($suites | ForEach-Object { $_.name })
$chosen = @(Select-Groups $Only $names $names)
$outcomes = New-Object System.Collections.ArrayList
$failed = 0
foreach ($entry in $suites) {
    if ($chosen -notcontains $entry.name) { continue }
    $file = if ($entry.ContainsKey('file')) { $entry.file } else { "$($entry.name)-tests.ps1" }
    $switches = @($entry.switches | Where-Object { $_ })
    if ($FailOnSkip) { $switches += '-FailOnSkip' }
    ''
    "================ $file $($switches -join ' ')"
    # Each suite runs in a PowerShell of its own, which is ended with everything it started should it
    # take far longer than it ever does.
    $summary = New-Object System.Collections.ArrayList
    $takeLine = { param($line) if ($line -match '^\w+: \d+ checks, ') { $null = $summary.Add($line) }; $line }
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $file)) + $switches
    Invoke-StreamedProgram -Program (Get-WindowsPowerShell) -Arguments $arguments -TimeoutSeconds (60 * $entry.minutes) -OnLine $takeLine
    $said = if ($summary.Count) { $summary -join '; ' } else { 'it left no summary' }
    if ($script:StreamedCode -eq 0 -and $summary.Count) { $verdict = 'passed' }
    else {
        $failed++
        $verdict = if ($script:StreamedCode -eq -1) { "FAILED (ended after $($entry.minutes) minutes)" } else { "FAILED (exit code $($script:StreamedCode))" }
    }
    $null = $outcomes.Add(('{0,-14} {1}: {2}' -f $entry.name, $verdict, $said))
}
''
'================ all suites'
$outcomes
exit [int]($failed -ne 0)
