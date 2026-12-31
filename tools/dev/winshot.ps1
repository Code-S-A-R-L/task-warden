# Launches the real Task Warden window (without activating it), captures it with PrintWindow and closes it.
#   .\tools\dev\winshot.ps1 -Name real -AppArgs '--page','Performance' -Seconds 5
#   .\tools\dev\winshot.ps1 -Name real -KeepOpen       leaves the window open; close it yourself
# The window is a test copy with a profile of its own: built-in settings, and your own are neither
# read nor written.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [string[]]$AppArgs = @(),
    [int]$Seconds = 5,              # how long the window has been up when the picture is taken
    [string]$OutDir = '',
    [switch]$KeepOpen,
    [string]$FilterText = ''        # typed into the filter box (which has to be the Windows edit control)
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
Assert-NotElevated 'winshot.ps1'

$code = 1
$left = $false
try {
    Open-Suite -Name 'winshot' -OutDir $OutDir -Keep:$KeepOpen   # (a copy that stays open keeps its profile folder)
    # A copy that is to stay open must not be a member of a job that ends with this script.
    $script:ProcessJob = New-Object TaskWardenTools.ProcessJob -ArgumentList (-not $KeepOpen), ([uint64]0)
    $copy = Start-App (@('--new-instance', '--no-activate', '--instance-name', "winshot$PID") + $AppArgs)
    $window = Wait-MainWindow $copy
    Start-Sleep -Seconds $Seconds
    if ($FilterText) {
        $edit = $Win::FindChild($window, 'EDIT')
        if ($edit -eq $NoWindow) { throw 'there is no Windows edit control in the window to type the filter into (it draws its own text box)' }
        if (-not $Win::SetText($edit, $FilterText)) { throw 'the filter box did not take the text' }
        Start-Sleep -Milliseconds 1500
    }
    $file = Join-Path $script:Suite.OutDir "$Name.png"
    Save-WindowPicture $window $file
    $copy.Refresh()
    $cpu = $copy.TotalProcessorTime.TotalSeconds
    'pid={0} cpu={1:N2}s ws={2:N1}MB private={3:N1}MB -> {4}' -f $copy.Id, $cpu, ($copy.WorkingSet64 / 1MB), ($copy.PrivateMemorySize64 / 1MB), $file
    if ($KeepOpen) {
        $left = $true
        $code = 0
        "left open; its profile folder is $($script:Suite.Profile)"
    } elseif (Close-Owned $copy) {
        "closed cleanly, exit code $($copy.ExitCode)"
        $code = [int]($copy.ExitCode -ne 0)
    } else { 'FAILED: it did not close when asked and was ended' }
} finally {
    if ($left) { $script:ProcessJob = $null }   # (let go of, not ended)
    Close-Suite
}
exit $code
