# Proves that copying only the changed parts of a frame leaves nothing stale in the window.
#
# Task Warden copies a frame to its window only where it differs from what the window already shows
# (Windows copies every rectangle drawn into a window to the graphics card and charges csrss.exe for
# it). With --debug-verify-present the app reads its window back after every frame and compares it
# with the frame, pixel for pixel. This script runs a real window through every page, scrolling,
# typing, selection, resizing, minimize and restore, in each drawing mode, and reports the result.
#
#   .\tools\tests\present-tests.ps1                 all cases
#   .\tools\tests\present-tests.ps1 -Only safe      one case (default | safe | scaled | scaled125 | jump | native-edit)
#
# Shows a window for about twenty seconds per case, never activated. It is a test copy with a profile
# of its own: built-in settings, and yours are neither read nor written.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'present-tests.ps1'

# Each page for so many milliseconds; the wheel turned over a list, and the pointer led across three rows.
$visit = { param([string]$Page, [int]$Milliseconds) "$(Get-ControlStep "page.$Page");wait:$Milliseconds" }
$scroll = { param([string]$List, [string]$Lines) Get-ControlStep $List -Step 'wheel' -Down 100 -Value $Lines }
$acrossRows = @(0, 30, 60 | ForEach-Object { "$(Get-ControlStep 'processes.table' -Down $_);wait:150" }) -join ';'
$tour = "wait:1500;$(& $visit 'performance' 1200);$(& $visit 'network' 1200);$(& $visit 'services' 700);$(& $scroll 'services.table' '-3');wait:500;" +
        "$(& $visit 'startup' 800);$(& $visit 'events' 600);$(& $visit 'counters' 800);$(& $visit 'find' 500);$(& $visit 'processes' 600);" +
        "details:;wait:700;$acrossRows;key:Down;wait:120;key:Down;wait:120;key:Up;wait:120;$(& $scroll 'processes.table' '-5');wait:700;" +
        "$(& $scroll 'processes.table' '4');wait:600;filter:sv;wait:800;filter:;wait:900;$(& $visit 'performance' 1500)"
$ownTextBox = @('--debug-fail', 'edit')   # (the Windows one draws itself, behind the program's back)
$cases = @(
    @{ id = 'default';     name = 'ordinary drawing (GDI text), own text box';                     args = $ownTextBox;                          glides = $true },
    @{ id = 'safe';        name = 'safe graphics (no GDI objects)';                                args = @('--safe-mode') + $ownTextBox;       glides = $false },
    @{ id = 'scaled';      name = 'ordinary drawing at 150% scale';                                args = @('--scale', '1.5') + $ownTextBox;    glides = $true },
    @{ id = 'scaled125';   name = 'ordinary drawing at 125% scale (rows of 32.5 pixels, rounded)'; args = @('--scale', '1.25') + $ownTextBox;   glides = $true },
    @{ id = 'jump';        name = 'ordinary drawing, lists jump instead of gliding';               args = @('--scroll', 'jump') + $ownTextBox;  glides = $false },
    @{ id = 'native-edit'; name = 'ordinary drawing with the Windows text box';                    args = @();                                  glides = $true }
)

# Keeps the window busy for a while: wheel steps (the whole list moves) and arrow keys (two rows
# change). Notes in $EditRows which pixel rows the Windows text boxes in it cover.
function Send-Activity([IntPtr]$Window, [int]$Milliseconds, [hashtable]$EditRows) {
    $activityClock = [Diagnostics.Stopwatch]::StartNew()
    for ($i = 0; $activityClock.ElapsedMilliseconds -lt $Milliseconds; $i++) {
        if ($i % 3 -eq 0) {   # down for a while, then up again
            $delta = if ([math]::Floor($i / 30) % 2 -eq 0) { -$Win::WHEEL_DELTA } else { $Win::WHEEL_DELTA }
            $null = $Win::PostMessage($Window, $Win::WM_MOUSEWHEEL, [IntPtr]([int64]$delta -shl 16), [IntPtr]((500 -shl 16) -bor 700))
        } else {
            $key = if ([math]::Floor($i / 20) % 2 -eq 0) { $Win::VK_DOWN } else { $Win::VK_UP }
            $null = $Win::PostMessage($Window, $Win::WM_KEYDOWN, [IntPtr]$key, [IntPtr]1)
        }
        foreach ($rows in @($Win::ChildRows($Window, 'EDIT'))) { $EditRows["$($rows[0])-$($rows[1])"] = $rows }
        Start-Sleep -Milliseconds 25
    }
}
function Move-TestWindow([IntPtr]$Window, [int]$X, [int]$Y, [int]$Width, [int]$Height) {
    $area = $Win::WorkArea()
    $null = $Win::SetWindowPos($Window, [IntPtr]::Zero, $area[0] + $X, $area[1] + $Y, $Width, $Height, $Win::SWP_NOACTIVATE -bor $Win::SWP_NOZORDER)
}

function Test-Case($Case) {
    $timing = Join-Path $script:Suite.OutDir "present_$($Case.id).txt"
    $log = Join-Path $script:Suite.OutDir "present_$($Case.id).log"
    $pictures = "$timing.in-place.png", "$timing.whole.png"   # (the program keeps the pair that differs most)
    Remove-Item -LiteralPath (@($timing, $log) + $pictures) -ErrorAction SilentlyContinue
    $editRows = @{}
    $verify = @('--debug-verify-present', '--debug-verify-frames', '--timing', $timing)
    $copy = Start-App (@('--new-instance', '--no-activate', '--instance-name', "present$PID", '--do', $tour, '--log', $log) + $verify + $Case.args)
    $window = Wait-MainWindow $copy
    Start-Sleep -Milliseconds 1500
    Move-TestWindow $window 80 60 1500 900;    Send-Activity $window 1800 $editRows
    Move-TestWindow $window 80 60 1000 700;    Send-Activity $window 1800 $editRows
    $null = $Win::ShowWindow($window, $Win::SW_SHOWMINNOACTIVE);  Send-Activity $window 1200 @{}
    $null = $Win::ShowWindow($window, $Win::SW_SHOWNOACTIVATE);   Send-Activity $window 1800 $editRows
    Move-TestWindow $window 180 120 1000 700;  Send-Activity $window 1500 $editRows
    Move-TestWindow $window 180 120 1301 811;  Send-Activity $window 2500 $editRows   # odd sizes: partial runs at the right edge
    # A pixel more, and one more: where the lists' edges fall between two pixels changes with the height
    # (the pane under the Processes list takes a share of it), and a list that moves its rows in place must
    # not care.
    Move-TestWindow $window 180 120 1301 812;  Send-Activity $window 1200 $editRows
    Move-TestWindow $window 180 120 1301 813;  Send-Activity $window 1200 $editRows
    # The tour has to be over (its last step shows the Performance page a second time) before the window is closed.
    $null = Wait-Until { @(Get-LogLines $log '^key ').Count -ge 3 } 30
    Start-Sleep -Milliseconds 6500
    Add-Result 'the window closes when asked, with exit code 0' ((Close-Owned $copy) -and $copy.ExitCode -eq 0) ('exit code 0x{0:X}' -f $copy.ExitCode)
    Add-StepResult $log

    $text = @(Get-LogLines $timing)
    $back = Get-Entry @($text | Where-Object { $_ -match '^window read back after' }) -1
    if ($back -notmatch '^window read back after (\d+) frames: (\d+) differed') { Add-Result 'the frames were read back' $false 'the program left no result'; return }
    $frames = [int]$Matches[1]; $differed = [int]$Matches[2]
    Add-Result 'enough frames were read back to mean something' ($frames -ge 20) "$frames frames"
    if ($Case.id -ne 'native-edit') { Add-Result 'the window shows every frame exactly' ($differed -eq 0) $back }
    elseif (-not $editRows.Count) { Add-Result 'the window has a Windows text box in it' $false 'none was seen, so this case is no different from the first' }
    else {
        # What is reported is the box around the pixels that differ in the worst frame.
        $exact = $differed -eq 0
        if (-not $exact -and $back -match 'pixels inside -?\d+,(-?\d+) - -?\d+,(-?\d+)') {
            $top = [int]$Matches[1]; $bottom = [int]$Matches[2]
            $exact = @($editRows.Values | Where-Object { $top -ge $_[0] - 1 -and $bottom -le $_[1] + 1 }).Count -gt 0
        }
        $told = "$back; text boxes in rows $(@($editRows.Keys) -join ', ')"
        Add-Result 'the window shows every frame exactly, or differs only where the Windows text box draws itself' $exact $told
    }
    # A frame in which only a list moved is made in place (its rows are moved, not drawn again); here
    # every such frame was also drawn whole and compared.
    $quiet = Get-Entry @($text | Where-Object { $_ -match '^frames made in place and then drawn whole again to compare' }) -1
    if ($quiet -match 'compare: (\d+), of which (\d+) differed') {
        Add-Result 'a frame made in place is the frame that drawing it whole gives' ([int]$Matches[2] -eq 0) $quiet
        if ([int]$Matches[2] -and (Test-Path -LiteralPath $pictures[0])) { Add-Note "the two frames that differ most, to lay side by side: $($pictures -join ' and ')" }
    }
    elseif ($Case.glides) { Add-Result 'a frame made in place is the frame that drawing it whole gives' $false 'no frame was made in place, though lists were scrolled' }
    else { Add-Note 'no frame was made in place in this mode, so there was none to compare with one drawn whole' }
    foreach ($line in $text | Where-Object { $_ -match '^copied to the window' -or $_ -match 'moved pixels already in the window' }) { Add-Note $line.Trim() }
}

$code = 1
try {
    $ids = @($cases | ForEach-Object { $_.id })
    $chosen = @(Select-Groups $Only $ids $ids)
    Open-Suite -Name 'present' -OutDir $OutDir
    foreach ($case in $cases) { if ($chosen -contains $case.id) { Invoke-Section $case.name { Test-Case $case } } }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
