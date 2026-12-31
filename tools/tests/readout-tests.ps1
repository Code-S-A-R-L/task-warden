# Tests the taskbar readout and the overlay on full-screen programs.
#
# These two put windows on the real screen, so this script does too, for about a minute in all:
#   - a small readout on your taskbar, left of the notification area. When a readout is there already
#     (your own copy of Task Warden shows one) the script says so and stops: the two would lie on top
#     of each other;
#   - with -FullScreen, a dark red window that fills the screen for about sixteen seconds, with the
#     overlay in its corner, and after it two more for about four seconds each: a maximized one and one
#     larger than the screen, over which there is no overlay. They end by themselves; nothing needs to
#     be pressed, and no key is pressed for you: the overlay's hotkey is tried inside the test copy.
#     What was in front before comes back.
# The copy under test runs in a sandbox (its own settings, its own registry key) and its ping goes
# to this computer (127.0.0.1): nothing is sent anywhere.
#
#   .\tools\tests\readout-tests.ps1               the readout on the taskbar
#   .\tools\tests\readout-tests.ps1 -FullScreen   also the overlay (takes the screen for a moment)
#   .\tools\tests\readout-tests.ps1 -Only menu    taskbar | menu | marks | overlay
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$FullScreen, [switch]$Keep, [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'readout-tests.ps1'

$pingHere = 'readout.pingHost=127.0.0.1'
$everyHalfSecond = 'wait:500;readout:;' * 70
$hidesItself = 'the taskbar of this machine hides itself, and the readout hides with it'
# Starts the copy under test, hidden in the notification area as it is when it starts at sign-in.
function Start-CopyUnderTest($Sandbox, [string]$Steps, [string]$Name) { return Start-Scripted $Sandbox $Steps $Name -More @('--debug-readout', '--hidden') }
function Get-States([string]$Log) { return Get-LogLines $Log '^readout: ' }
function Get-LatestState([string]$Log) { return Get-Entry @(Get-States $Log) -1 }

# What "tw taskbar" says: the taskbar, its scale, the notification area, the end of the buttons.
function Get-Taskbar {
    $said = Invoke-Tw @('taskbar')
    $place = @{ Bar = $null; Scale = 1.0; TrayLeft = $null; ButtonsEnd = $null; Hidden = $false; Said = $said.Text.Trim() }
    foreach ($line in $said.Lines) {
        if ($line -match '^taskbar\s+(-?\d+),(-?\d+) - (-?\d+),(-?\d+)') { $place.Bar = @([int]$Matches[1], [int]$Matches[2], [int]$Matches[3], [int]$Matches[4]) }
        if ($line -match '^taskbar\s.*?(\d+) dpi') { $place.Scale = [int]$Matches[1] / 96.0 }
        if ($line -match '^notification area\s+(-?\d+),') { $place.TrayLeft = [int]$Matches[1] }
        if ($line -match '^buttons end at\s+(-?\d+)') { $place.ButtonsEnd = [int]$Matches[1] }
        if ($line -match '^on screen\s+no\b') { $place.Hidden = $true }
    }
    return $place
}

# How red a part of a picture is on average: the full-screen test window is dark red, the overlay grey.
function Get-Redness([System.Drawing.Bitmap]$Picture, [int]$Left, [int]$Top, [int]$Right, [int]$Bottom) {
    $sum = 0; $count = 0
    for ($x = $Left; $x -lt $Right; $x += 4) {
        for ($y = $Top; $y -lt $Bottom; $y += 4) { $pixel = $Picture.GetPixel($x, $y); $sum += $pixel.R - $pixel.B; $count++ }
    }
    return [int]($sum / [math]::Max(1, $count))
}

$tests = @{}
$tests['taskbar'] = {
    $place = Get-Taskbar
    if ($place.Hidden) { Add-Skip 'the readout lies on the taskbar' $hidesItself; return }
    $found = $place.Bar -and $null -ne $place.TrayLeft -and $null -ne $place.ButtonsEnd
    Add-Result 'the taskbar, its notification area and the end of its buttons can be found' $found ($place.Said -replace '\s*\r?\n\s*', ' | ')
    if (-not $found) { throw 'without knowing where the taskbar is there is nothing to measure the readout against' }
    $picture = Join-Path $script:Suite.OutDir 'readout-picture.png'
    Remove-Item -LiteralPath $picture -ErrorAction SilentlyContinue
    $run = Start-CopyUnderTest (New-Sandbox @($pingHere)) "wait:4500;readout:;readoutshot:$picture;$everyHalfSecond" 'taskbar'
    $null = @(Wait-LogLines $run.Log '^readout: ' 2)
    $state = Get-LatestState $run.Log
    if ($state -notmatch '^readout: shown=1 why="" rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+) columns=(\d+)') { throw "the readout does not show: $state" }
    $left = [int]$Matches[1]; $top = [int]$Matches[2]; $right = [int]$Matches[3]; $bottom = [int]$Matches[4]; $columns = [int]$Matches[5]
    Add-Result 'it shows, as it comes: CPU, memory, network up and down' ($columns -eq 2 -and $state -match 'items=cpu,ram,up,down\b') $state
    $inside = $top -ge $place.Bar[1] -and $bottom -le $place.Bar[3] -and $left -ge $place.Bar[0]
    Add-Result 'it lies on the taskbar' $inside "$left,$top - $right,$bottom within $($place.Bar -join ',')"
    $gap = $place.TrayLeft - $right
    $close = $gap -ge 0 -and $gap -le 24 * $place.Scale
    Add-Result 'left of the notification area (the arrow that shows hidden icons), and close to it' $close "$gap pixels between them, at a scale of $($place.Scale)"
    $clear = $state -match 'buttonsKnown=1 buttonsEnd=(-?\d+)' -and $left -ge [int]$Matches[1]
    Add-Result 'and clear of the taskbar''s buttons' $clear "left edge $left, buttons end at $($place.ButtonsEnd)"
    $window = $Win::FindTitled($run.Copy.Id, 'Task Warden taskbar readout')
    $front = $Win::GetForegroundWindow()
    Add-Result 'it took no focus' ($window -ne $NoWindow -and $Win::OwnerOf($front) -ne $run.Copy.Id) "in front: a window of class '$($Win::ClassOf($front))'"
    $style = $Win::ExtendedStyle($window)
    $wanted = $Win::WS_EX_NOACTIVATE -bor $Win::WS_EX_TOOLWINDOW -bor $Win::WS_EX_TOPMOST -bor $Win::WS_EX_LAYERED
    $told = 'extended style 0x{0:X8}' -f $style
    Add-Result 'its window can never be activated, has no taskbar button of its own, and stays on top' (($style -band $wanted) -eq $wanted) $told
    Add-Result 'its picture was drawn' (Test-Path -LiteralPath $picture) $picture
    Add-StepResult $run.Log
}

$tests['menu'] = {   # choosing what it shows, from its right-click menu
    if ((Get-Taskbar).Hidden) { Add-Skip 'the readout''s menu' $hidesItself; return }
    $box = New-Sandbox @($pingHere)
    $steps = "wait:4000;$(Get-ControlStep 'readout.ping');readoutmenu:;$(Get-ControlStep 'readout.gpu');readoutmenu:;" +
             "$(Get-ControlStep 'readout.clock');readoutmenu:;wait:7000;readout:;" +
             "$(Get-ControlStep 'readout.bytes');readoutmenu:;wait:1500;readout:;" +
             'readoutroom:120;wait:600;readout:;readoutroom:20;wait:600;readout:;readoutroom:-1;wait:600;readout:;' +
             "$(Get-ControlStep 'readout.show');readoutmenu:;wait:800;readout:;$(Get-ControlStep 'exit');settings:;wait:60000"
    $run = Start-CopyUnderTest $box $steps 'menu'
    $states = @(Wait-LogLines $run.Log '^readout: ' 6 40)
    $all = $states[0] -match 'items=cpu,ram,up,down,gpu,clock,ping\b' -and $states[0] -match 'columns=4\b'
    Add-Result 'ticking Ping, GPU usage and CPU frequency adds them' $all $states[0]
    Add-Result 'with little room beside the buttons it shows fewer items' ($states[2] -match '^readout: shown=1' -and $states[2] -match 'columns=1 room=120\b') $states[2]
    Add-Result 'with no room it hides rather than cover a button, and says why' ($states[3] -match '^readout: shown=0 why="[^"]*room[^"]*"') $states[3]
    Add-Result 'and comes back when there is room again' ($states[4] -match '^readout: shown=1' -and $states[4] -match 'columns=4\b') $states[4]
    Add-Result 'Hide this readout hides it' ($states[5] -match '^readout: shown=0 why="[^"]+"') $states[5]
    Add-StepResult $run.Log
    # (Exit Task Warden, from the Settings menu: the settings are written on the way out.)
    Add-Result 'Exit Task Warden ends the copy that was hidden in the notification area' ($run.Copy.WaitForExit(15000) -and $run.Copy.ExitCode -eq 0)
    $saved = @(Get-LogLines $box.SettingsFile '^readout\.')
    Add-Result 'the ping host set in the settings file is the one in use (this test sends nothing off this computer)' ($saved -contains $pingHere)
    $missing = @('readout.show=0', 'readout.items=cpu,ram,up,down,gpu,clock,ping', 'readout.bytesPerSecond=1' | Where-Object { $saved -notcontains $_ })
    Add-Result 'the choices are kept in the settings file' ($missing.Count -eq 0) ($saved -join '; ')
    Stop-Owned $run.Copy

    $run = Start-CopyUnderTest $box "wait:4000;readout:;$(Get-ControlStep 'readout.show');settings:;wait:1500;readout:;wait:60000" 'menu2'
    $states = @(Wait-LogLines $run.Log '^readout: ' 2 30)
    Add-Result 'the next start keeps it hidden' ($states[0] -match '^readout: shown=0 why="[^"]+"') $states[0]
    Add-Result 'Settings > Taskbar readout > Show on the taskbar brings it back' ($states[1] -match '^readout: shown=1') $states[1]
}

$script:FrontBefore = $NoWindow
$tests['overlay'] = {   # a program that fills the screen: the readout steps aside, the overlay appears
    $script:FrontBefore = $Win::GetForegroundWindow()
    $scale = (Get-Taskbar).Scale
    # Twelve seconds in which the full-screen window comes up and is looked at, then the hotkey twice,
    # then long enough to see the window go. (The "log:" lines say afterwards which state came when.)
    $steps = 'wait:3500;readout:;' + 'wait:500;readout:;' * 24 +
             'log:hotkey, first;overlaykey:;wait:900;readout:;log:hotkey, second;overlaykey:;wait:900;readout:;log:hotkey, done;' + $everyHalfSecond
    $run = Start-CopyUnderTest (New-Sandbox @($pingHere, 'overlay.enabled=1', 'readout.show=1')) $steps 'overlay'
    $null = @(Wait-LogLines $run.Log '^readout: ' 3 30)
    $state = Get-LatestState $run.Log
    $waiting = $state -match 'overlay: on=1 shown=0 why="[^"]+"' -and $state -match 'registered=1'
    Add-Result 'switched on, with nothing full-screen in front: the overlay stays away, its hotkey is registered' $waiting $state
    Add-Result 'the readout is on the taskbar meanwhile' ($state -match '^readout: shown=1') $state

    # (Its console stays hidden: where new consoles open in Windows Terminal, that window would come up a moment
    # after the test window and take the front from it.)
    $game = Start-Owned $victim @('hang', '--fullscreen', '--after', '90000', '--life', '16', '--tag', "ro$PID") -Window Hidden
    $window = Wait-MainWindow $game 8
    # A game is the program in front; a window started by a script is not, until it is clicked. When it
    # does not get there, whatever is in front is somebody else's window, and the rest is not tried.
    $inFront = Wait-Until { $Win::GetForegroundWindow() -eq $window -or $Win::ActivateOwn($window) } 3
    if (-not $inFront) { throw 'Windows did not let the full-screen test window come to the front' }
    $null = Wait-Until { (Get-LatestState $run.Log) -match 'overlay: on=1 shown=1' } 5
    Start-Sleep -Milliseconds 700
    $state = Get-LatestState $run.Log
    $shown = $state -match 'overlay: on=1 shown=1 why="" rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+)'
    if (-not $shown) {
        $front = $Win::GetForegroundWindow()
        $owner = $Win::OwnerOf($front)
        $whose = if ($front -eq $window) { 'the full-screen test window itself' } else { "a window of class '$($Win::ClassOf($front))' of process $owner ($((Get-Process -Id $owner -ErrorAction SilentlyContinue).ProcessName))" }
        throw "the overlay does not show over the full-screen window (in front: $whose): $state"
    }
    $left = [int]$Matches[1]; $top = [int]$Matches[2]; $right = [int]$Matches[3]; $bottom = [int]$Matches[4]
    $cornered = $left -ge 0 -and $top -ge 0 -and $left -le 60 * $scale -and $top -le 60 * $scale -and $right - $left -gt 100
    Add-Result 'over the full-screen window the overlay shows, in the corner' $cornered $state
    Add-Result 'and the taskbar readout has stepped aside' ($state -match '^readout: shown=0 why="[^"]*full-screen[^"]*"') $state
    Add-Result 'the full-screen program is still the one in front: the overlay took no focus' ($Win::GetForegroundWindow() -eq $window)
    $overlay = $Win::FindTitled($run.Copy.Id, 'Task Warden overlay')
    $style = $Win::ExtendedStyle($overlay)
    $wanted = $Win::WS_EX_TRANSPARENT -bor $Win::WS_EX_NOACTIVATE
    $through = $overlay -ne $NoWindow -and ($style -band $wanted) -eq $wanted
    Add-Result 'its window lets every click through to the program underneath, and can never be activated' $through ('extended style 0x{0:X8}' -f $style)

    $shot = Join-Path $script:Suite.OutDir 'overlay-screen.png'
    $width = $right - $left; $height = $bottom - $top; $apart = 40
    Save-ScreenPicture @($left, $top, ($right + $apart + $width), $bottom) $shot
    $picture = New-Object System.Drawing.Bitmap $shot
    try {
        $panel = Get-Redness $picture 0 0 $width $height
        $beside = Get-Redness $picture ($width + $apart) 0 $picture.Width $height
    } finally { $picture.Dispose() }
    $told = "redness where the overlay is: $panel; beside it, where the test window shows: $beside"
    Add-Result 'it is really on the screen, in front of the full-screen window' ($beside -gt 15 -and $panel -lt $beside / 2) $told
    $late = @(Get-LogLines $run.Log '^hotkey, first').Count -gt 0
    if ($late) { throw 'this machine was too slow for the timetable of the test: the hotkey was tried before the overlay had been looked at' }

    # The hotkey's own code, asked for inside the copy: no key is pressed on this computer. (That
    # Windows has taken the hotkey is what registered=1 said.)
    $null = @(Wait-LogLines $run.Log '^hotkey, done' 1 20)
    $lines = @(Get-LogLines $run.Log '^(readout: |hotkey, )')
    $first = [array]::IndexOf($lines, 'hotkey, first'); $second = [array]::IndexOf($lines, 'hotkey, second')
    $off = $lines[$first - 1] -match 'overlay: on=1 shown=1' -and $lines[$first + 1] -match 'overlay: on=1 shown=0 why="[^"]+"'
    Add-Result 'the hotkey switches it off' $off $lines[$first + 1]
    Add-Result 'and on again' ($lines[$second + 1] -match 'overlay: on=1 shown=1') $lines[$second + 1]
    if (-not $game.WaitForExit(20000)) { throw 'the full-screen test window did not end by itself' }
    $back = Wait-Until { $now = Get-LatestState $run.Log; $now -match '^readout: shown=1' -and $now -match 'overlay: on=1 shown=0' } 10
    Add-Result 'when the program is gone the overlay goes and the readout is back on the taskbar' $back (Get-LatestState $run.Log)

    # Windows that take up the screen without being full-screen programs. (That a maximized one reaches
    # over the whole monitor happens only where no taskbar keeps a strip for itself.)
    $ordinary = @(
        @{ how = '--maximized'; what = 'an ordinary maximized window' }
        @{ how = '--oversized'; what = 'a window that is larger than the screen, with its title bar in sight,' }
    )
    foreach ($case in $ordinary) {
        $other = Start-Owned $victim @('hang', $case.how, '--after', '90000', '--life', '12', '--tag', "ro$PID") -Window Hidden
        $window = Wait-MainWindow $other 8
        $inFront = Wait-Until { $Win::GetForegroundWindow() -eq $window -or $Win::ActivateOwn($window) } 3
        if (-not $inFront) { throw "Windows did not let $($case.what) come to the front" }
        $before = @(Get-States $run.Log).Count
        $null = Wait-Until { @(Get-States $run.Log).Count -ge $before + 6 } 10   # (they come every half second; samples every second)
        if ($Win::GetForegroundWindow() -ne $window) { throw "something else came in front of $($case.what)" }
        $states = @(Get-States $run.Log | Select-Object -Skip ($before + 2))
        $away = $states.Count -gt 0 -and @($states | Where-Object { $_ -notmatch 'overlay: on=1 shown=0' }).Count -eq 0
        Add-Result "$($case.what) is not taken for a full-screen program: the overlay stays away" $away (Get-Entry $states -1)
        Stop-Owned $other
    }
}
# The two items that are more than a figure of the moment: how full the drive is that Windows is on, and
# what became of the latest pings (to this computer itself: nothing leaves it), drawn as a row of marks.
$tests['marks'] = {
    if ((Get-Taskbar).Hidden) { Add-Skip 'the drive and the pings on the readout' $hidesItself; return }
    $picture = Join-Path $script:Suite.OutDir 'readout-marks.png'
    Remove-Item -LiteralPath $picture -ErrorAction SilentlyContinue
    # (A ping every five seconds: after thirteen there are three.)
    $run = Start-CopyUnderTest (New-Sandbox @($pingHere, 'readout.items=space,link')) "wait:13000;readout:;readoutshot:$picture;wait:1500" 'marks'
    $state = Get-Entry @(Wait-LogLines $run.Log '^readout: ' 1 30) 0
    Add-Result 'it shows both' ($state -match '^readout: shown=1' -and $state -match 'items=link,space\b') $state
    $drive = ([Environment]::GetFolderPath('Windows')).Substring(0, 2)
    $disk = Get-CimInstance Win32_LogicalDisk -Filter "DeviceID='$drive'"
    $used = if ($disk -and $disk.Size) { 100 - 100 * $disk.FreeSpace / $disk.Size } else { -1 }
    $said = if ($state -match 'space=(\S+) (\d+)%') { @{ Drive = $Matches[1]; Used = [int]$Matches[2] } } else { $null }
    $right = $said -and $said.Drive -eq $drive -and [math]::Abs($said.Used - $used) -le 1.5
    Add-Result 'the drive Windows is on, and how full it is' $right "it says $(if ($said) { "$($said.Drive) $($said.Used)%" } else { 'nothing' }); Windows says $drive $([math]::Round($used, 1))%"
    $marks = if ($state -match 'link=(\S+) \((\d+) marks, (\d+) lost\)') { @{ Now = $Matches[1]; Count = [int]$Matches[2]; Lost = [int]$Matches[3] } } else { $null }
    Add-Result 'the pings so far, each answered' ($marks -and $marks.Now -eq 'ok' -and $marks.Count -ge 2 -and $marks.Lost -eq 0) $(if ($marks) { "$($marks.Count) marks, $($marks.Lost) lost, the latest: $($marks.Now)" } else { $state })
    # The picture: an answered ping is a green mark, and there is no red one.
    $green = 0; $red = 0
    if (Wait-Until { Test-Path -LiteralPath $picture } 5) {
        $drawn = New-Object System.Drawing.Bitmap $picture
        try {
            for ($x = 0; $x -lt $drawn.Width; $x++) {
                for ($y = 0; $y -lt $drawn.Height; $y++) {
                    $pixel = $drawn.GetPixel($x, $y)
                    if ($pixel.G -ge 200 -and $pixel.R -le 170 -and $pixel.B -le 170) { $green++ }
                    if ($pixel.R -ge 200 -and $pixel.G -le 130 -and $pixel.B -le 130) { $red++ }
                }
            }
        } finally { $drawn.Dispose() }
    }
    Add-Result 'answered pings are drawn as green marks, and none as a red one' ($green -ge 30 -and $red -eq 0) "$green green pixels, $red red"
    Add-StepResult $run.Log
}

# What was in front before the full-screen window gets the front back.
$giveBack = {
    $front = $script:FrontBefore
    if ($front -ne $NoWindow -and $Win::IsWindow($front) -and $Win::GetForegroundWindow() -ne $front) { $null = $Win::Activate($front) }
}

$code = 1
try {
    $known = @('taskbar', 'menu', 'marks', 'overlay')
    $default = if ($FullScreen) { $known } else { @('taskbar', 'menu', 'marks') }
    $chosen = @(Select-Groups $Only $known $default)
    if ($chosen -contains 'overlay' -and -not $FullScreen) { throw 'the group "overlay" takes the whole screen for about half a minute: say so with -FullScreen' }
    Open-Suite -Name 'readout' -OutDir $OutDir -Keep:$Keep
    if ($Win::FindVisibleTitled('Task Warden taskbar readout') -ne $NoWindow) {
        throw 'a copy of Task Warden is showing its readout on the taskbar already. Hide it (Settings > Taskbar readout) or close that copy, then run this again.'
    }
    $victim = Build-Helper 'victim'
    if ($chosen -contains 'taskbar') { Invoke-Section 'the readout on the taskbar' $tests['taskbar'] }
    if ($chosen -contains 'menu') { Invoke-Section 'choosing what it shows, from its right-click menu' $tests['menu'] }
    if ($chosen -contains 'marks') { Invoke-Section 'the drive Windows is on, and the history of pings' $tests['marks'] }
    if ($chosen -contains 'overlay') { Invoke-Section 'a program that fills the screen: the readout steps aside, the overlay appears' $tests['overlay'] -Cleanup $giveBack }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
