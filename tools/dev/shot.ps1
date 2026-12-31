# Renders Task Warden offscreen and writes a PNG (used while developing to check the UI). Opens no
# window. The copy has a profile of its own: built-in settings, and your own are neither read nor written.
#   .\tools\dev\shot.ps1 -Name proc_tree -AppArgs '--mode','tree'
#   .\tools\dev\shot.ps1 -Name t1 -Script 'wait:2500;select:1234;key:apps' -ShowLog
# Exit code 0: the picture was made, every step of the script found what it names, and the copy had
# nothing to report against itself.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [string[]]$AppArgs = @(),
    [string]$Size = '1280x820',
    [int]$Delay = 4000,
    [string]$Script = '',
    [switch]$ShowLog,
    [string]$OutDir = ''
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
Assert-NotElevated 'shot.ps1'

$code = 1
try {
    Open-Suite -Name 'shot' -OutDir $OutDir
    $shot = Join-Path $script:Suite.OutDir "$Name.png"
    $log = Join-Path $script:Suite.OutDir "$Name.log"
    Remove-Item -LiteralPath $shot, $log -ErrorAction SilentlyContinue
    $arguments = @('--screenshot', $shot, '--size', $Size, '--delay', "$Delay") + $AppArgs
    if ($Script) { $arguments += @('--do', $Script, '--log', $log) }
    Open-ProcessJob
    $copy = Start-App $arguments
    $ended = $copy.WaitForExit(60000 + $Delay)
    $made = Test-Picture $shot   # (one that shows something)
    if (-not $ended) { 'TIMEOUT: the copy was ended' }
    elseif ($copy.ExitCode -ne 0 -or -not $made) { 'FAILED: exit code 0x{0:X}, picture made: {1}' -f $copy.ExitCode, $made }
    else {
        $lost = @(Get-FailedSteps $log)
        $noticed = Get-ReportProblem $copy   # (what the copy noticed about itself: see testlib.ps1)
        if ($lost.Count) { "FAILED: steps that found nothing: $($lost -join '; ')   $shot" }
        elseif ($noticed) { "FAILED: $noticed   $shot" }
        else { "ok $shot"; $code = 0 }
    }
    if ($ShowLog) { Get-LogLines $log }
} finally { Close-Suite }
exit $code
