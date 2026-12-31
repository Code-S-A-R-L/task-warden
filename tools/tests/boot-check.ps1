# After a restart of Windows with the capture from boot turned on: did Windows record from boot, and
# does Task Warden read it? The one check that takes a real restart, so no suite can make it.
#
#   1. Turn the capture on: Settings > Process history > Capture from boot, or as administrator
#        tw history boot on
#   2. Restart Windows and sign in.
#   3. From an administrator prompt:
#        powershell -ExecutionPolicy Bypass -File tools\tests\boot-check.ps1
#
# It uses the tw.exe of the build folder (-Tool names another), and reads the recording into the history
# that copies of Task Warden running as administrator keep, as such a copy does by itself when it starts.
# It changes nothing else: turning the capture off again is left to you (tw history boot off). What it
# found is also kept in build\tests\out\boot-check.txt: counts, and the names of Windows' own programs.
#
# Exit code: 0 every check passed, 1 one failed, 2 it could not run (no administrator rights, no tw.exe).
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string]$Tool = '')
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repository = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Tool) { $Tool = Join-Path $repository 'build\release\tw.exe' }
$outFolder = Join-Path $repository 'build\tests\out'
$kept = Join-Path $outFolder 'boot-check.txt'
$lines = New-Object System.Collections.Generic.List[string]
$failed = 0

function Write-Line([string]$Text) { $lines.Add($Text); $Text }
function Add-Check([string]$Name, [bool]$Passed, [string]$Detail = '') {
    if (-not $Passed) { $script:failed++ }
    Write-Line ('{0}  {1}{2}' -f $(if ($Passed) { 'PASS' } else { 'FAIL' }), $Name, $(if ($Detail) { "  ($Detail)" } else { '' }))
}
# Runs tw.exe to its end. What it prints goes through a file (--out), which is UTF-8 whatever the console is.
function Invoke-Tool([string[]]$Arguments) {
    $file = [IO.Path]::GetTempFileName()
    try {
        $start = New-Object Diagnostics.ProcessStartInfo
        $start.FileName = $Tool
        $start.Arguments = (@($Arguments + @('--out', $file)) | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' '
        $start.UseShellExecute = $false
        $start.RedirectStandardError = $true
        $start.CreateNoWindow = $true
        $process = [Diagnostics.Process]::Start($start)
        $errors = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        return [pscustomobject]@{ Code = $process.ExitCode; Text = [IO.File]::ReadAllText($file); Errors = $errors }
    } finally {
        Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
    }
}

# A field of an exported record; empty when the record has none of that name (one that is not known is left out).
function Get-Field($Record, [string]$Name) {
    $field = $Record.PSObject.Properties[$Name]
    if ($field -and $null -ne $field.Value) { return $field.Value }
    return ''
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$administrator = (New-Object Security.Principal.WindowsPrincipal $identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $administrator) { 'This check reads what Windows recorded from boot, which takes administrator rights: run it from an administrator prompt.'; exit 2 }
if (-not (Test-Path -LiteralPath $Tool)) { "There is no ${Tool}: build first (.\build.ps1), or name a tw.exe with -Tool."; exit 2 }

$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$up = (Get-Date) - $boot
Write-Line ('Windows started {0:yyyy-MM-dd HH:mm:ss}, {1:0.0} hours ago.' -f $boot, $up.TotalHours)

# ---- what is registered, and whether the sessions started with Windows
$status = Invoke-Tool @('history', 'boot', 'status')
$on = $status.Code -eq 0 -and $status.Text -match 'Capture from boot is on'
Add-Check 'the capture from boot is on' $on $(if ($on) { '' } else { 'turn it on, restart Windows, and run this again' })
$sessions = @($status.Text -split '\r?\n' | Where-Object { $_ -match '^\s+\S.*: (registered|not registered)' })
$fine = @($sessions | Where-Object { $_ -match ': registered\b' -and $_ -notmatch 'in part' -and $_ -match 'started fine when Windows last started' })
Add-Check 'its trace sessions are registered and started when Windows last started' ($sessions.Count -ge 1 -and $fine.Count -eq $sessions.Count) "$($fine.Count) of $($sessions.Count) sessions"
$recorded = @($sessions | Where-Object { $_ -match ', [\d.,]+ ?(B|KB|MB|GB)\b' })
Add-Check 'they have written a recording' ($recorded.Count -ge 1) "$($recorded.Count) of $($sessions.Count) sessions have a file"

# ---- reading it into the history
$import = Invoke-Tool @('history', 'boot', 'import')
$added = if ($import.Text -match '(\d+) processes added') { [int]$Matches[1] } else { -1 }
if ($import.Errors -match 'Task Warden is running and keeps the history') {
    Write-Line 'NOTE  a copy of Task Warden running as administrator has the history open: it reads the recording itself when it starts, so what it read is looked at below.'
} else {
    Add-Check 'tw history boot import reads the recording' ($import.Code -eq 0 -and $added -ge 0) $(if ($added -ge 0) { "$added processes added" } else { "exit $($import.Code): $($import.Errors.Trim())" })
}

# ---- what is in the history now
$export = Join-Path ([IO.Path]::GetTempPath()) "tw-boot-check-$PID.json"
try {
    $said = Invoke-Tool @('history', 'export', $export)
    $records = @()
    if ($said.Code -eq 0 -and (Test-Path -LiteralPath $export)) {
        # (Windows PowerShell hands a list read from JSON on as one thing: it is taken apart here.)
        $read = Get-Content -LiteralPath $export -Raw -Encoding UTF8 | ConvertFrom-Json
        $records = @($read | ForEach-Object { $_ })
    }
    $fromBoot = @($records | Where-Object { (Get-Field $_ 'fromBootTrace') -eq $true })
    Add-Check 'the history holds processes that came from the boot-time trace' ($fromBoot.Count -ge 10) "$($fromBoot.Count) of $($records.Count) records"
    $early = @('smss.exe', 'csrss.exe', 'wininit.exe', 'services.exe', 'lsass.exe', 'winlogon.exe')
    $seen = @($early | Where-Object { $name = $_; @($fromBoot | Where-Object { (Get-Field $_ 'name') -eq $name }).Count -gt 0 })
    Add-Check 'among them the programs Windows starts first' ($seen.Count -ge 3) ($seen -join ', ')
    $starts = @($fromBoot | ForEach-Object { try { [DateTime]::Parse("$(Get-Field $_ 'start')", [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AdjustToUniversal -bor [Globalization.DateTimeStyles]::AssumeUniversal) } catch { } } | Sort-Object)
    if ($starts.Count) {
        $after = ($starts[0] - $boot.ToUniversalTime()).TotalSeconds
        Add-Check 'the first of them started within two minutes of Windows itself' ($after -ge -60 -and $after -le 120) ('{0:0} seconds after' -f $after)
    } else {
        Add-Check 'the first of them started within two minutes of Windows itself' $false 'no start time could be read'
    }
    $gone = @($fromBoot | Where-Object { "$(Get-Field $_ 'end')" -ne '' })
    Add-Check 'and some that had ended before anybody could look' ($gone.Count -ge 1) "$($gone.Count) have ended"
} finally {
    Remove-Item -LiteralPath $export -ErrorAction SilentlyContinue   # (it holds command lines)
}

Write-Line ''
Write-Line ('boot-check: {0}' -f $(if ($failed) { "$failed failed" } else { 'all passed' }))
Write-Line 'The capture stays on. To turn it off: tw history boot off (as administrator), or Settings > Process history.'
$null = New-Item -ItemType Directory -Force $outFolder
[IO.File]::WriteAllLines($kept, $lines)
exit $(if ($failed) { 1 } else { 0 })
