# Drives a console program from outside, for tests: attaches to the console of a process, types
# keys into it and writes what its screen shows to a file.
#   tools\dev\console-drive.ps1 -ProcessId 1234 -Keys 'F|expect:names containing|text:victim|ENTER|wait:500' -Out screen.txt
#
# Steps, separated by '|':
#   a single character     the key with that character on it
#   shift:<letter>         the key of that letter, with Shift held
#   UP DOWN PGUP PGDN HOME END ENTER ESC DEL BACK F5
#   text:<string>          the characters alone, for an input line. They carry no key, so a program
#                          that is not reading text (the rescue console showing its list, where K ends
#                          the selected program) does nothing with them.
#   expect:<string>        go on only when the screen shows this, within three seconds
#   wait:<milliseconds>
# Anything else is an error. On an error nothing further is typed, the file holds one line that begins
# with DRIVER FAILED, and the exit code is 1.
#
# -WindowOut <file> also writes down the handle of the window the console is shown in.
# Must run in a process of its own: it gives up its own console to attach to the other one.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [Parameter(Mandatory = $true)][int]$ProcessId,
    [string]$Keys = '',
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$WindowOut = '',
    [int]$Settle = 400
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding $false
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if ($WindowOut) { $WindowOut = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WindowOut) }
$codes = @{ UP = 0x26; DOWN = 0x28; PGUP = 0x21; PGDN = 0x22; HOME = 0x24; END = 0x23; ENTER = 0x0D; ESC = 0x1B; DEL = 0x2E; BACK = 0x08; F5 = 0x74 }
$characters = @{ ENTER = [char]13; ESC = [char]27; BACK = [char]8 }   # the keys among them that type something

try {
    $steps = @($Keys -split '\|' | Where-Object { $_ -ne '' })
    foreach ($step in $steps) {   # all of them, before the first key is pressed
        if ($step.Length -ne 1 -and $step -notmatch '^(text:.*|expect:.+|wait:\d+|shift:[A-Za-z])$' -and -not $codes.ContainsKey($step)) { throw "unknown step '$step'" }
    }
    # (The Windows calls alone, not all of testlib.ps1: what goes wrong from here on has to end up in the file.)
    Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.cs'))) -IgnoreWarnings
    [TaskWardenTools.ConsoleDriver]::Attach($ProcessId)
    foreach ($step in $steps) {
        if ($step -match '^wait:(\d+)$') { Start-Sleep -Milliseconds ([int]$Matches[1]); continue }
        if ($step -match '^text:(.*)$') {
            foreach ($character in $Matches[1].ToCharArray()) { [TaskWardenTools.ConsoleDriver]::TypeCharacter($character); Start-Sleep -Milliseconds 15 }
            continue
        }
        if ($step -match '^expect:(.+)$') {
            $wanted = $Matches[1]
            $clock = [Diagnostics.Stopwatch]::StartNew()
            while (-not [TaskWardenTools.ConsoleDriver]::Screen().Contains($wanted)) {
                if ($clock.ElapsedMilliseconds -gt 3000) { throw "the screen does not show '$wanted'" }
                Start-Sleep -Milliseconds 100
            }
            continue
        }
        if ($step -match '^shift:(.)$') { [TaskWardenTools.ConsoleDriver]::PressShiftedLetter($Matches[1][0]); Start-Sleep -Milliseconds 120; continue }
        if ($codes.ContainsKey($step)) { [TaskWardenTools.ConsoleDriver]::PressKey($codes[$step], $(if ($characters.ContainsKey($step)) { $characters[$step] } else { [char]0 })) }
        else { [TaskWardenTools.ConsoleDriver]::PressCharacterKey($step[0]) }
        Start-Sleep -Milliseconds 120
    }
    Start-Sleep -Milliseconds $Settle
    if ($WindowOut) { [IO.File]::WriteAllText($WindowOut, [TaskWardenTools.ConsoleDriver]::Window().ToString(), $utf8) }
    [IO.File]::WriteAllText($Out, [TaskWardenTools.ConsoleDriver]::Screen(), $utf8)
} catch {
    # (Not printed: the console of this process is the other program's by now.)
    [IO.File]::WriteAllText($Out, "DRIVER FAILED: $($_.Exception.Message)", $utf8)
    exit 1
}
exit 0
