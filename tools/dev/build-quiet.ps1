# Runs build.ps1 and prints only what needs attention: errors (with -Warnings, warnings too), each
# once, and the final line. When the build fails for a reason that is not a compiler message - no
# Visual Studio, no CMake, a wrong parameter - the end of its output is printed instead.
#   .\tools\dev\build-quiet.ps1 [-Config Debug] [-Target tw] [-Clean] [-Warnings] [-Max 40]
# Exit code: that of build.ps1.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [string]$Target = '',
    [switch]$Clean,
    [switch]$Warnings,
    [ValidateRange(1, 10000)][int]$Max = 40
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')

$root = $script:RepositoryRoot
$arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'build.ps1'), '-Config', $Config)
if ($Target) { $arguments += @('-Target', $Target) }
if ($Clean) { $arguments += '-Clean' }
$build = Invoke-Program -Program (Get-WindowsPowerShell) -Arguments $arguments -Folder $root -TimeoutSeconds 7200
$said = @($build.Lines) + @($build.Errors -split '\r?\n' | Where-Object { $_ -ne '' })

$pattern = ': error|: fatal error|LNK\d+|CMake Error'
if ($Warnings) { $pattern += '|: warning' }
# Shorter paths: those of this repository without its folder, those of the Windows SDK as <sdk>.
$notes = @($said | Where-Object { $_ -match $pattern } | ForEach-Object {
        $_.Replace("$root\", '') -replace '(?i)[a-z]:\\[^:]*?\\Windows Kits\\\d+\\+include\\[\d.]+\\+', '<sdk>\'
    } | Select-Object -Unique)
$notes | Select-Object -First $Max
if ($notes.Count -gt $Max) { "... ($($notes.Count - $Max) more)" }
if ($build.Code -ne 0) {
    if (-not $notes.Count) { $said | Select-Object -Last 20 }
    "BUILD FAILED (exit code $($build.Code))"
    exit $build.Code
}
$said | Where-Object { $_ -match 'Build OK' } | Select-Object -Last 1
exit 0
