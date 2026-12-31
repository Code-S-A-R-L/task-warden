# Everyday behaviour that the other suites do not cover.
#
#   covered   a window that is entirely behind another program's window knows it (it then brings its
#             picture up to date less often), and knows as well when it can be seen again
#   finder    the lookup behind the window finder names the program that owns a window
#   columns   dragging a column's edge in the heading of a list moves that edge, and no other column
#   pages     a page that fails is made anew, and is left out when it goes on failing
#   zoom      the zoom of the Settings menu and of Ctrl+Plus, Ctrl+Minus and Ctrl+0 scales everything in the window
#
# "covered" and "finder" show two windows for about half a minute, in front of what is on the screen
# but never activated; the others are drawn off screen. The test copies have a profile or a sandbox of
# their own: built-in settings, and yours are neither read nor written.
#
#   .\tools\tests\ui-tests.ps1
#   .\tools\tests\ui-tests.ps1 -Only finder
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'ui-tests.ps1'

$tests = @{}

# Puts a window at a place of the main screen, in front of every other, without activating it. Windows
# does not always put a window that turns topmost in front of the ones that are topmost already (it has
# been seen to put it behind them): `$Over` is a window of the test that it has to end up in front of,
# which is then put right behind it.
function Show-InFront([IntPtr]$Window, [int[]]$Bounds, [IntPtr]$Over = [IntPtr]::Zero) {
    $width = $Bounds[2] - $Bounds[0]; $height = $Bounds[3] - $Bounds[1]
    $moved = $Win::SetWindowPos($Window, $Win::HWND_TOPMOST, $Bounds[0], $Bounds[1], $width, $height, $Win::SWP_NOACTIVATE)
    if (-not $moved) { throw 'Windows did not move the test window' }
    if ($Over -ne [IntPtr]::Zero) { $null = $Win::SetWindowPos($Over, $Window, 0, 0, 0, 0, $Win::SWP_NOMOVE -bor $Win::SWP_NOSIZE -bor $Win::SWP_NOACTIVATE) }
}
# Another program's window: a plain opaque one that does nothing and is never activated. It is gone
# after $Life seconds at the latest. (Only its console is hidden, not the window.)
function Start-Cover([int]$Life) { return Start-Owned $victim @('cover', '--life', "$Life", '--tag', "ui$PID") -Window Hidden }
# Runs a copy off screen with a script. Returns @{ Copy; Log }; Complete-Hidden waits for its end.
function Start-Hidden([string]$Name, [string]$Size, [string]$Steps) {
    $picture = Join-Path $script:Suite.OutDir "ui-$Name.png"; $log = Join-Path $script:Suite.OutDir "ui-$Name.log"
    Remove-Item -LiteralPath $picture, $log -ErrorAction SilentlyContinue
    $copy = Start-App @('--screenshot', $picture, '--size', $Size, '--scale', '1', '--delay', '500', '--do', $Steps, '--log', $log)
    return @{ Copy = $copy; Log = $log }
}
function Complete-Hidden($Run, [int]$WaitSeconds = 60) {
    if ($Run.Copy.WaitForExit($WaitSeconds * 1000)) { return }
    Stop-Owned $Run.Copy
    throw "a copy that was drawn off screen was not done after $WaitSeconds seconds"
}

# ---------------------------------------------------------------- behind another program's window
# What the copy has said so far to the question whether it is covered: 0 or 1, once for every "state:".
function Read-Covered([string]$Log) { foreach ($line in @(Get-LogLines $Log '^state: ')) { if ($line -match ' covered=([01])\b') { $Matches[1] } } }

# Waits for the next answers and returns them, but for the first two: those can come from a look the
# copy took before the windows were where they are now. What is supposed to be seen in that place is
# looked at before and after; when it is something else, the answers mean nothing.
function Watch-Covered([string]$Log, $Seen, [IntPtr]$SeenWindow, [string]$SeenName) {
    $answers = 8
    # (The window manager takes a moment to put a new order of windows on the screen: asked at once, it
    # can still name the window that was in front before.)
    $null = Wait-Until { -not $Win::InTheWay($Seen.Id, $SeenWindow) } 5
    $wrong = $Win::InTheWay($Seen.Id, $SeenWindow)
    if ($wrong) { throw "$SeenName should be on the screen, but there is $wrong" }
    $before = @(Read-Covered $Log).Count
    if (-not (Wait-Until { @(Read-Covered $Log).Count -ge $before + $answers } 40)) { throw 'the copy stopped saying whether it is covered' }
    $wrong = $Win::InTheWay($Seen.Id, $SeenWindow)
    if ($wrong) { throw "something came in front of $SeenName meanwhile: $wrong" }
    return @(Read-Covered $Log | Select-Object -Skip ($before + 2))
}

$tests['covered'] = {
    $area = $Win::WorkArea()
    $place = @(($area[0] + 60), ($area[1] + 60), [math]::Min($area[0] + 960, $area[2] - 60), [math]::Min($area[1] + 700, $area[3] - 60))
    $run = Start-Scripted (New-Sandbox @('trayIcon=0')) ('wait:1000;state:;' * 100) 'covered'
    $window = Wait-MainWindow $run.Copy
    Show-InFront $window $place
    Start-Sleep -Milliseconds 500
    $open = @(Watch-Covered $run.Log $run.Copy $window 'the test copy')
    Add-Result 'in the open it does not take itself to be covered' ($open.Count -and $open -notcontains '1') "covered, a second apart: $($open -join ' ')"

    # Another program's window, in front of all of it.
    $cover = @(($place[0] - 30), ($place[1] - 30), ($place[2] + 30), ($place[3] + 30))
    $other = Start-Cover 60
    $otherWindow = Wait-MainWindow $other
    Show-InFront $otherWindow $cover -Over $window
    Start-Sleep -Milliseconds 500
    $behind = @(Watch-Covered $run.Log $other $otherWindow 'the covering window')
    Add-Result 'behind another program''s window it knows that it is covered' ($behind.Count -and $behind -notcontains '0') "covered, a second apart: $($behind -join ' ')"
    Stop-Owned $other
    $back = Wait-Until { (Get-Entry @(Read-Covered $run.Log) -1) -eq '0' } 10
    Add-Result 'and that it can be seen again when that window has gone' $back
    Add-StepResult $run.Log
}

# ---------------------------------------------------------------- the window finder
$tests['finder'] = {
    $area = $Win::WorkArea()
    $other = Start-Cover 30
    $otherWindow = Wait-MainWindow $other
    Show-InFront $otherWindow @($area[0], $area[1], ($area[0] + 500), ($area[1] + 400))
    $x = $area[0] + 250; $y = $area[1] + 200
    if (-not (Wait-Until { $Win::OwnerAt($x, $y) -eq $other.Id } 5)) { throw "the test window should be on the screen, but there is $($Win::InTheWay($other.Id, $otherWindow))" }
    $said = Invoke-Tw @('window-at', "$x", "$y")
    $right = $said.Text -match "^$($other.Id)\s" -and $said.Text -match 'victim\.exe'
    Add-Result 'it names the program whose window is there' $right $said.Text.Trim()
}

# ---------------------------------------------------------------- the width of columns
# The list of processes in a window with width to spare. One of its columns (Name) takes up whatever is
# left over: that must not make the others give way under the pointer.
#
# The step "columns:" writes a line that says where the columns of the page's list are, left to right,
# and the rows of the heading, all in the window's own units:
#   columns: header=48,78; Name=184,742; PID=742,804; ...
# "press:x,y" holds the left button down there, "release:x,y" lets go; "move:x,y" is in between. (These
# steps go by position because that is what is tested: where the edge is, and where it goes.)
$columnsWidth = 1700     # of the window: more than the columns take as they come
$narrowest = 36          # no column of the list may be made narrower (minWidth in src\ui\table.h)

function Read-Columns([string]$Line) {
    $found = @{ Top = $null; Bottom = $null; Columns = @() }
    foreach ($entry in (($Line -replace '^columns:\s*', '') -split ';')) {
        if ($entry -notmatch '^\s*(.+?)=(-?[\d.]+),(-?[\d.]+)\s*$') { continue }
        $name = $Matches[1]; $from = [double]$Matches[2]; $to = [double]$Matches[3]
        if ($name -eq 'header') { $found.Top = $from; $found.Bottom = $to }
        else { $found.Columns += [pscustomobject]@{ Name = $name; Left = $from; Right = $to } }
    }
    if ($null -eq $found.Top -or $found.Columns.Count -lt 4) { throw "the step columns: does not say where the heading and its columns are: '$Line'" }
    return $found
}
# Starts a copy that says where the columns are, carries out the steps, and may say it again.
function Start-ColumnsRun([string]$Name, [string]$Steps) {
    return Start-Hidden $Name "${columnsWidth}x900" "wait:2500;$(Get-ControlStep 'page.processes');wait:500;columns:;$Steps"
}
# What it said, one entry for each time, $Count of them.
function Complete-ColumnsRun($Run, [int]$Count) {
    Complete-Hidden $Run
    $lines = @(Get-LogLines $Run.Log '^columns: ')
    if ($lines.Count -ne $Count) { throw "the copy said $($lines.Count) times where its columns are, and not $Count times; steps that found nothing: $(@(Get-FailedSteps $Run.Log) -join '; ')" }
    foreach ($line in $lines) { Read-Columns $line }
}
# What differs from what it should be when the right edge of column number $At has moved by $By: its own
# left edge and all before it stay, all after it move along. Nothing: it is right.
function Compare-Columns($Before, $After, [int]$At, [double]$By) {
    if ($After.Columns.Count -ne $Before.Columns.Count) { return "$($After.Columns.Count) columns instead of $($Before.Columns.Count)" }
    for ($i = 0; $i -lt $Before.Columns.Count; $i++) {
        $was = $Before.Columns[$i]; $is = $After.Columns[$i]
        $sides = @{ side = 'left'; moved = $is.Left - $was.Left; wanted = $(if ($i -gt $At) { $By } else { 0 }) },
                 @{ side = 'right'; moved = $is.Right - $was.Right; wanted = $(if ($i -ge $At) { $By } else { 0 }) }
        foreach ($s in $sides) {
            if ([math]::Abs($s.moved - $s.wanted) -gt 1) { "the $($s.side) edge of $($is.Name) moved by $([math]::Round($s.moved, 1)) instead of $($s.wanted)" }
        }
    }
}

$tests['columns'] = {
    $look = @(Complete-ColumnsRun (Start-ColumnsRun 'columns' '') 1)[0]
    $names = @($look.Columns | ForEach-Object { $_.Name })
    $flexible = [array]::IndexOf($names, 'Name')
    if ($flexible -lt 0) { throw "there is no column 'Name' among $($names -join ', ')" }
    if ($look.Columns[-1].Right -gt $columnsWidth) { throw 'test setup: the columns take more than the window has, so there is no width to spare' }
    # Another one to the right of it: wide enough to be made narrower, and not the last.
    $ordinary = @(($flexible + 1)..($names.Count - 2) | Where-Object { $look.Columns[$_].Right - $look.Columns[$_].Left -ge 90 }) | Select-Object -First 1
    if ($null -eq $ordinary) { throw 'test setup: no column to the right of Name is wide enough for this' }
    $y = [math]::Round(($look.Top + $look.Bottom) / 2)

    $cases = @(
        foreach ($at in $ordinary, $flexible) {
            $x = $look.Columns[$at].Right
            foreach ($by in 60, -30) {
                $steps = "press:$x,$y;wait:60;move:$($x + $by / 2),$y;wait:60;move:$($x + $by),$y;wait:60;release:$($x + $by),$y;wait:100;columns:;wait:2500;columns:"
                @{ at = $at; by = $by; run = Start-ColumnsRun "columns-$at$(if ($by -gt 0) { '-wider' } else { '-narrower' })" $steps }
            }
            @{ at = $at; by = $null; run = Start-ColumnsRun "columns-$at-fit" "dblclick:$x,$y;wait:300;columns:" }
        }
    )
    foreach ($case in $cases) {
        $name = $names[$case.at]
        $which = if ($case.at -eq $flexible) { "the edge of $name, which takes up the spare width," } else { "the edge of $name, to the right of the column that takes up the spare width," }
        if ($null -eq $case.by) {
            $said = @(Complete-ColumnsRun $case.run 2)
            $width = $said[1].Columns[$case.at].Right - $said[1].Columns[$case.at].Left
            $fits = $width -ge $narrowest -and $width -le $columnsWidth
            Add-Result "a double click on the edge of $name gives it a width that makes sense" $fits "it was $([math]::Round($said[0].Columns[$case.at].Right - $said[0].Columns[$case.at].Left)) wide and is $([math]::Round($width)) wide"
        } else {
            $said = @(Complete-ColumnsRun $case.run 3)
            $setup = @(Compare-Columns $look $said[0] 0 0)
            if ($setup.Count) { throw "test setup: the columns are not where they were in the copy before: $($setup -join '; ')" }
            $off = @(Compare-Columns $said[0] $said[1] $case.at $case.by)
            Add-Result "$which dragged by $($case.by): it is where the pointer is, the columns before it stay, those after it move along" ($off.Count -eq 0) ($off -join '; ')
            $later = @(Compare-Columns $said[1] $said[2] 0 0)
            Add-Result 'and a few samples later it still is' ($later.Count -eq 0) ($later -join '; ')
        }
        Add-StepResult $case.run.Log
    }
}

# ---------------------------------------------------------------- a page that fails
# The step "failpage:" makes a page fail when it gets its next sample. After the first failure it is made
# anew a few samples later, after the second it takes twice as long, after the third the program leaves
# it out and offers a button. "state:" says which page is shown (none while it is out) and how often it
# has been made.
$tests['pages'] = {
    $fail = Get-ControlStep 'page.network' -Step 'failpage'
    $steps = "wait:2500;$(Get-ControlStep 'page.network');wait:1500;state:;$fail;wait:9000;state:;$fail;wait:13000;state:;" +
             "$fail;wait:4000;state:;wait:12000;state:;$(Get-ControlStep 'page.retry');wait:1500;state:"
    $run = Start-Hidden 'pages' '1300x800' $steps
    Complete-Hidden $run 90
    $states = @(Get-LogLines $run.Log '^state: ' | ForEach-Object { if ($_ -match '^state: page=(\w*) .*\bbuilt=(\d+)') { "$($Matches[1]) $($Matches[2])" } })
    if ($states.Count -ne 6) { throw "the copy said $($states.Count) times which page it shows, and not 6 times; steps that found nothing: $(@(Get-FailedSteps $run.Log) -join '; ')" }
    $said = @(Get-LogLines $run.Log '^toast.*: Network ')
    $told = "page and how often it was made: $($states -join ', ')"
    $first = $states[0] -eq 'Network 1' -and $states[1] -eq 'Network 2'
    $announced = @($said | Where-Object { $_ -match 'error.*ran into a problem and is tried again' }).Count -eq 1 -and @($said | Where-Object { $_ -match 'is working again' }).Count -ge 1
    Add-Result 'a page that fails is made anew after a moment, and the program says both' ($first -and $announced) $told
    Add-Result 'so it is after a second failure' ($states[2] -eq 'Network 3') $told
    $stopped = @($said | Where-Object { $_ -match 'error.*ran into a problem and has stopped updating' }).Count -eq 1
    Add-Result 'after the third it is left out, stays out, and the program says so' ($stopped -and $states[3] -eq ' 3' -and $states[4] -eq ' 3') $told
    Add-Result 'the button in its place brings it back' ($states[5] -eq 'Network 4') $told
    Add-Result 'none of this ends the program' ($run.Copy.ExitCode -eq 0) "exit $($run.Copy.ExitCode)"
    Add-StepResult $run.Log
}

# ---------------------------------------------------------------- zoom
# "options:" says the zoom that is set and the scale the window draws at, "columns:" where the columns of the
# list are, in the window's own units. The copy is drawn off screen at scale 1, so its scale is the zoom alone.
$tests['zoom'] = {
    $width = 1700
    $said = { param($line) if ($line -match ' zoom=(\d+) scale=([\d.]+)') { "$($Matches[1])% at $([double]$Matches[2])" } else { 'nothing' } }
    $steps = "wait:2500;$(Get-ControlStep 'page.processes');wait:500;options:;columns:;$(Get-ControlStep 'zoom.80');settings:;wait:500;options:;columns:;" +
             "$(Get-ControlStep 'zoom.150');settings:;wait:300;options:;key:ctrl+subtract;wait:300;options:;key:ctrl+0;wait:300;options:;key:ctrl+add;wait:300;options:;" +
             "$(Get-ControlStep 'zoom.200');settings:;wait:300;key:ctrl+add;wait:300;options:;wait:1500"
    $run = Start-Hidden 'zoom' "${width}x900" $steps
    Complete-Hidden $run
    $lines = @(Get-LogLines $run.Log '^options: ')
    if ($lines.Count -ne 7) { throw "the copy said $($lines.Count) times what its options are, and not 7 times; steps that found nothing: $(@(Get-FailedSteps $run.Log) -join '; ')" }
    $seen = @($lines | ForEach-Object { & $said $_ })
    Add-Result 'it starts at 100%' ($seen[0] -eq '100% at 1') $seen[0]
    Add-Result 'the menu sets 80%, and the window draws that much smaller' ($seen[1] -eq '80% at 0.8') $seen[1]
    # The window is as wide as before, so in its own units it has a quarter more room: the list reaches that much further.
    $looks = @(Get-LogLines $run.Log '^columns: ' | ForEach-Object { Read-Columns $_ })
    if ($looks.Count -ne 2) { throw "the copy said $($looks.Count) times where its columns are, and not twice" }
    $further = $looks[1].Columns[-1].Right - $looks[0].Columns[-1].Right
    Add-Result 'the list has a quarter more room at 80%' ([math]::Abs($further - $width / 4) -le 10) "its last column ends $([math]::Round($further)) further right; $($width / 4) expected"
    Add-Result 'the menu sets 150%' ($seen[2] -eq '150% at 1.5') $seen[2]
    Add-Result 'Ctrl+Minus goes one step down' ($seen[3] -eq '125% at 1.25') $seen[3]
    Add-Result 'Ctrl+0 goes back to 100%' ($seen[4] -eq '100% at 1') $seen[4]
    Add-Result 'Ctrl+Plus goes one step up' ($seen[5] -eq '110% at 1.1') $seen[5]
    Add-Result 'at the largest step Ctrl+Plus changes nothing' ($seen[6] -eq '200% at 2') $seen[6]
    Add-Result 'none of this ends the program' ($run.Copy.ExitCode -eq 0) "exit $($run.Copy.ExitCode)"
    Add-StepResult $run.Log
}

$titles = [ordered]@{
    covered = 'a window entirely behind another program''s window'
    finder  = 'which program owns the window at a point (the lookup behind the window finder)'
    columns = 'dragging the edge of a column'
    pages   = 'a page that fails'
    zoom    = 'the zoom of everything in the window'
}

$code = 1
try {
    $known = @($titles.Keys)
    $groups = @(Select-Groups $Only $known $known)
    Open-Suite -Name 'ui' -OutDir $OutDir
    $victim = Build-Helper 'victim'
    foreach ($group in $known) { if ($groups -contains $group) { Invoke-Section $titles[$group] $tests[$group] } }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
