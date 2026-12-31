# Part of rescue-tests.ps1, which dot-sources it: getting in front of a program that has the screen
# and will not let go. These groups take over the screen for some seconds each.
#
# Whatever happens in them, the display is put back on the desktop it was on before the programs of
# the group are ended ($returnHome, which runs in a finally block).
Set-StrictMode -Version Latest
if (-not (Get-Command Invoke-Section -ErrorAction SilentlyContinue)) { throw 'this is a part of tools\tests\rescue-tests.ps1: run that' }

$script:HomeDesktop = ''
function Test-Home { return $Desktops::Shown() -eq $script:HomeDesktop }
function Save-Home {
    $script:HomeDesktop = $Desktops::Shown()
    if (-not $script:HomeDesktop) { throw 'the desktop the user is looking at cannot be told (is the screen locked?)' }
}
$returnHome = {
    if ($script:HomeDesktop -and -not (Test-Home)) {
        $null = $Desktops::SwitchTo($script:HomeDesktop)
        Start-Sleep -Milliseconds 300
    }
}

# A window that covers the screen, stays on top and has stopped responding: what a hung game looks
# like to Windows. Returns its process and window once Windows calls it hung (after five seconds
# without an answer).
function Start-HungWindow([string]$Tag) {
    # (Its console stays hidden: a console window that came up after it would be one more window in front.)
    $process = Start-Owned $victim @('hang', '--fullscreen', '--topmost', '--after', '1000', '--life', '24', '--tag', $Tag) -Window Hidden
    $window = Wait-MainWindow $process 10
    if (-not (Wait-Until { $Win::IsHungAppWindow($window) } 12)) { throw 'the full-screen test window never counted as hung' }
    return @{ Process = $process; Window = $window }
}
# Is our window the one in front, within a moment? Is it above the hung one?
function Add-FrontResults([IntPtr]$Ours, [IntPtr]$Hung) {
    $front = Wait-Until { $Win::GetForegroundWindow() -eq $Ours } 5 100
    Add-Result 'it is the foreground window' $front "in front: a window of class '$($Win::ClassOf($Win::GetForegroundWindow()))'"
    $above = $Win::IsTopmost($Ours) -or $Win::DepthOf($Ours) -lt $Win::DepthOf($Hung)
    Add-Result 'it is above the topmost full-screen window' $above "depth $($Win::DepthOf($Ours)) against $($Win::DepthOf($Hung))"
    $aside = $Win::IsIconic($Hung) -or -not $Win::IsWindowVisible($Hung)
    Add-Note "the hung window was also moved out of the way: $aside (best effort; Task Warden is in front either way)"
}
# What the screen shows where the window is, to look at afterwards. (A display that cannot be read is no failure.)
function Save-Scene([IntPtr]$Window, [string]$Name) {
    $bounds = $Win::Bounds($Window)
    try { Save-ScreenPicture $bounds (Join-Path $script:Suite.OutDir "$Name.png") } catch { }
}

# ---------------------------------------------------------------- over a hung, topmost, full-screen window (about 12 s of the screen)
$tests['summon-fresh'] = {   # started fresh, the way Ctrl+Shift+Esc starts it
    Save-Home
    $report = Join-Path $script:Suite.Profile 'summon-rescue.txt'
    $hung = Start-HungWindow "s1$PID"
    $copy = Start-App @('--instance-name', "S1$PID", '--summon', '--rescue-test', '2500', '--rescue-log', $report)
    $window = Wait-MainWindow $copy
    Add-FrontResults $window $hung.Window
    Start-Sleep -Milliseconds 1500
    Save-Scene $window 'summon1'
    Add-Result 'it stayed on the normal desktop (no rescue screen needed)' ((Test-Home) -and -not (Test-Path -LiteralPath $report))
    Add-Result 'the hung program still exists, ready to be ended from the list' (-not $hung.Process.HasExited)
}
$tests['summon-running'] = {   # a copy is already running, and a second one is started to call for it
    Save-Home
    $box = New-Sandbox @('trayIcon=0')
    $copy = Start-App @('--instance-name', "S2$PID", '--no-activate') -Sandbox $box
    $window = Wait-MainWindow $copy
    $hung = Start-HungWindow "s2$PID"
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $second = Start-App @('--instance-name', "S2$PID", '--summon') -Sandbox $box
    $handedOver = $second.WaitForExit(8000)
    $took = $clock.ElapsedMilliseconds
    Add-Result 'the second copy hands over to the running one and exits' ($handedOver -and $second.ExitCode -eq 0) "$took ms"
    Add-FrontResults $window $hung.Window
    Start-Sleep -Milliseconds 1000
    Save-Scene $window 'summon2'
    Stop-Owned $hung.Process
    Add-Result 'it steps back down from topmost once the hung window is gone' (Wait-Until { -not $Win::IsTopmost($window) } 5)
}
$tests['summon-hung'] = {   # the running copy is itself hung: the second one must take its place
    Save-Home
    $box = New-Sandbox @('trayIcon=0')
    $first = Start-App @('--instance-name', "S3$PID", '--no-activate', '--debug-hang', '1500') -Sandbox $box
    $null = Wait-MainWindow $first
    Start-Sleep -Seconds 3
    $second = Start-App @('--instance-name', "S3$PID", '--summon') -Sandbox $box
    $replaced = $first.WaitForExit(15000)
    $null = Wait-MainWindow $second
    Start-Sleep -Seconds 2   # time for a copy too many to come up, if the watcher of the first took this for a crash
    Add-Result 'a hung copy is replaced by the new one' ($replaced -and -not $second.HasExited)
    $copies = @(Get-OwnedProcesses $AppFile "--instance-name S3$PID\b")
    Add-Result 'and by no other' ($copies.Count -eq 1 -and $copies[0].Id -eq $second.Id) "$($copies.Count) copies running"
}

# ---------------------------------------------------------------- Direct3D exclusive full screen (about 15 s of the screen)
$tests['exclusive'] = {
    Save-Home
    $said = Join-Path $script:Suite.OutDir 'exclusive_victim.txt'
    $report = Join-Path $script:Suite.OutDir 'exclusive_rescue.txt'
    Remove-Item -LiteralPath $said, $report, "$report.png" -ErrorAction SilentlyContinue
    $target = Start-Owned $victim @('exclusive', '--after', '1500', '--life', '30', '--tag', "x$PID") -OutputFile $said -Window Hidden
    $targetWindow = Wait-MainWindow $target 10
    $state = Get-Entry @(Wait-LogLines $said '^exclusive ' 1 10) 0   # (it reports once it has asked for the display)
    if ($state -notmatch 'state=1') { Add-Skip 'a hung program in exclusive full screen' "Windows did not give the test program the display for itself here ($state)"; return }
    if (-not (Wait-Until { $Win::IsHungAppWindow($targetWindow) } 12)) { throw 'the full-screen test window never counted as hung' }
    $ownedBefore = $Win::DisplayTakenExclusively()
    $copy = Start-App @('--instance-name', "SX$PID", '--summon', '--rescue-test', '3000', '--rescue-log', $report)
    $window = Wait-MainWindow $copy
    Start-Sleep -Milliseconds 1500
    Save-Scene $window 'exclusive'
    Add-Note 'windows over Task Warden, front to back:'
    $Win::Over($window)
    Add-Note "depth (0 is in front): Task Warden $($Win::DepthOf($window)), hung window $($Win::DepthOf($targetWindow))"
    Add-Note "$state; display owned exclusively before: $ownedBefore, after: $($Win::DisplayTakenExclusively())"
    Add-Result 'the rescue screen opened by itself' (Wait-Until { Test-Path -LiteralPath $report } 12)
    Start-Sleep -Milliseconds 500
    $text = @(Get-LogLines $report) -join "`n"
    Add-Result 'the display really showed Task Warden there' ($text -match '(?m)^onScreen=1$' -and $text -match '(?m)^foreground=1$')
    Add-Result 'the hung program was already selected, ready for Delete' ($text -match "selected=victim\.exe\($($target.Id)\)")
    Add-Result 'the user is on their own desktop afterwards' (Wait-Until { Test-Home } 8) "on '$($Desktops::Shown())'"
}

# ---------------------------------------------------------------- the rescue screen (a private desktop for about 3 s, twice)
# Waits for the display to leave the user's desktop; returns the name of the one it is on then.
function Wait-Away {
    $null = Wait-Until { -not (Test-Home) -and $Desktops::Shown() -ne '' } 15 100
    return $Desktops::Shown()
}
$tests['rescue-screen'] = {
    Save-Home
    $report = Join-Path $script:Suite.OutDir 'rescue.txt'
    Remove-Item -LiteralPath $report, "$report.png" -ErrorAction SilentlyContinue
    $tag = "SR$PID"
    $switches = @('--instance-name', $tag, '--no-activate', '--rescue-screen', '--rescue-test', '3000', '--rescue-log', $report)
    $copy = Start-App $switches -Sandbox (New-Sandbox @('trayIcon=0'))
    $seen = Wait-Away
    Add-Result 'the display switched to a private desktop' ($seen -like 'TaskWardenRescue*') "saw '$seen'"
    $reported = Wait-Until { Test-Path -LiteralPath $report } 15
    Add-Result 'and came back by itself' (Wait-Until { Test-Home } 10) "on '$($Desktops::Shown())'"
    Start-Sleep -Milliseconds 1000
    $text = @(Get-LogLines $report) -join "`n"
    $listed = if ($text -match '(?m)^processes=(\d+)$') { [int]$Matches[1] } else { 0 }
    $full = $reported -and $text -match '(?m)^foreground=1$' -and $listed -gt 50
    Add-Result 'Task Warden was the foreground window there, with a full process list' $full "$listed processes"
    Add-Result 'the display really showed it there' ($text -match '(?m)^onScreen=1$')
    $others = if ($text -match '(?m)^processesWithWindows=(\d+)$') { [int]$Matches[1] } else { 0 }
    Add-Result 'other programs'' windows are still seen from there' ($others -gt 0) "$others programs with windows"
    $copies = @(Get-OwnedProcesses $AppFile "--instance-name $tag\b")
    Add-Result 'its copy has exited, the watching copy lives on' (-not $copy.HasExited -and $copies.Count -eq 1) "$($copies.Count) copies running"
}
$tests['rescue-stuck'] = {   # the copy on the rescue screen stops responding: the watching copy must bring the user back by itself
    Save-Home
    $switches = @('--instance-name', "SW$PID", '--no-activate', '--rescue-screen', '--rescue-child-args', '--debug-hang 1200')
    $null = Start-App $switches -Sandbox (New-Sandbox @('trayIcon=0'))
    $seen = Wait-Away
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $back = Wait-Until { Test-Home } 20
    $told = "saw '$seen', back after $([math]::Round($clock.Elapsed.TotalSeconds, 1)) s"
    Add-Result 'a rescue screen that stops responding is abandoned and the user brought back' ($seen -like 'TaskWardenRescue*' -and $back) $told
}
