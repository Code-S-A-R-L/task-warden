# Rescue tests: puts Task Warden into the situations it is meant to survive and checks that it does.
#   tools\tests\rescue-tests.ps1                 every group that does not take over the screen
#   tools\tests\rescue-tests.ps1 -Only crash     one or more of: console, faults, exhaust, memory, crash, kill, busy, cpu
#   tools\tests\rescue-tests.ps1 -Only summon,exclusive,rescue      these take over the screen for some seconds each
#
#   console    the rescue console, and ending programs with it       (one minimized console)
#   faults     each optional library damaged in turn, every page visited                (off screen)
#   exhaust    drawing objects and window handles really used up         (two consoles, else off screen)
#   memory     a hard limit on the memory the program may use                           (off screen)
#   crash      crashes, the ladder of recovery, and what is not a crash        (windows, not activated)
#   kill       programs that resist being ended                                         (off screen)
#   busy       a thread of the program itself caught in a loop                          (off screen)
#   cpu        every core taken by high-priority work for about 8 seconds      (windows, not activated)
#   summon     over a hung, topmost, full-screen window; over a hung copy             (takes the screen)
#   exclusive  over a hung program in Direct3D exclusive full screen                  (takes the screen)
#   rescue     the rescue screen on its private desktop                               (takes the screen)
#
# Every program started here - the copies, the test programs, and whatever those start - belongs to a
# job of this script and is ended with it, also when the script is interrupted; the test programs end
# themselves after a fixed time on top of that. The copies have a profile or a sandbox of their own:
# your settings and your history are neither read nor written. "kill" ends test programs only: the
# copy that does it makes sure of what is selected before every such step.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'rescue-tests.ps1'

# The checks of each group: name -> block. One file for each kind of trouble.
$tests = @{}
foreach ($part in 'console', 'faults', 'crash', 'kill', 'screen') { . (Join-Path $PSScriptRoot "rescue-tests.$part.ps1") }

# Which of them make up a group, with their headings.
$groups = @(
    @{ name = 'console'; sections = @(
            @{ test = 'console'; title = 'the rescue console (needs only ntdll and kernel32)' }
            @{ test = 'console-end'; title = 'ending programs the way the rescue console does' }) }
    @{ name = 'faults'; sections = @(@{ test = 'faults'; title = 'damaged system libraries: each one in turn, every page visited' }) }
    @{ name = 'exhaust'; sections = @(@{ test = 'exhaust'; title = 'handle exhaustion, for real (the process uses up its own quota)' }) }
    @{ name = 'memory'; sections = @(@{ test = 'memory'; title = 'memory limits (a job refuses the process allocations beyond the limit)' }) }
    @{ name = 'crash'; sections = @(
            foreach ($crash in $crashes) { @{ test = "crash-$($crash.how)"; title = "recovers from $($crash.what)" } }
            @{ test = 'crash-ladder'; title = 'a copy that keeps crashing' }
            @{ test = 'crash-ended'; title = 'a copy that is ended on purpose' }) }
    @{ name = 'kill'; sections = @(
            @{ test = 'kill-aim'; title = 'a script that ends programs makes sure of its aim' }
            @{ test = 'kill-stubborn'; title = 'ending a program that denies everybody the right to end it' }
            @{ test = 'kill-tree'; title = 'ending a program with everything it started' }
            @{ test = 'kill-twins'; title = 'ending two programs that restart each other' }) }
    @{ name = 'busy'; sections = @(@{ test = 'busy'; title = 'a thread of the program itself caught in a loop' }) }
    @{ name = 'cpu'; sections = @(@{ test = 'cpu'; title = 'CPU starvation: every core busy with high-priority threads' }) }
    @{ name = 'summon'; screen = $true; sections = @(
            @{ test = 'summon-fresh'; title = 'started over a hung, topmost, full-screen window' }
            @{ test = 'summon-running'; title = 'called for while a copy is running behind a hung, topmost, full-screen window' }
            @{ test = 'summon-hung'; title = 'called for while the running copy is itself hung' }) }
    @{ name = 'exclusive'; screen = $true; sections = @(@{ test = 'exclusive'; title = 'a hung program in Direct3D exclusive full screen' }) }
    @{ name = 'rescue'; screen = $true; sections = @(
            @{ test = 'rescue-screen'; title = 'the rescue screen' }
            @{ test = 'rescue-stuck'; title = 'a rescue screen that stops responding' }) }
)

$code = 1
try {
    $known = @($groups | ForEach-Object { $_.name })
    $chosen = @(Select-Groups $Only $known @($groups | Where-Object { -not $_.ContainsKey('screen') } | ForEach-Object { $_.name }))
    Open-Suite -Name 'rescue' -OutDir $OutDir
    $app = Get-BuiltProgram $AppFile           # (what the copies in all of these are)
    $tool = Get-BuiltProgram $ShippedToolFile
    $victim = Build-Helper 'victim'
    foreach ($group in $groups) {
        if ($chosen -notcontains $group.name) { continue }
        foreach ($section in $group.sections) {
            if ($group.ContainsKey('screen')) { Invoke-Section $section.title $tests[$section.test] -Cleanup $returnHome }
            else { Invoke-Section $section.title $tests[$section.test] }
        }
    }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
