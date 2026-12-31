# Tests the process history: the History page, the files it keeps, the tw commands, its settings and
# the switch for capture from boot.
#
# Copies that write anything run in a sandbox (--sandbox <folder>): the history files, the settings and
# what would be machine-wide registry entries live in that folder and under a key of its own in
# HKCU\Software\TaskWardenTest. Nothing real is changed and no administrator rights are needed. The
# processes whose history is looked at are copies of the test program (helpers\victim.cpp), started and
# ended here; the program finds them the way it finds everything, by watching what runs on this
# machine, so what else is running meanwhile gets into the sandbox's history too and goes with it.
# Windows of test copies show for up to half a minute each and are never activated.
#
#   .\tools\tests\history-tests.ps1                      the groups that need no rights
#   .\tools\tests\history-tests.ps1 -Only files,boot     page | files | restart | settings | boot | import
#   .\tools\tests\history-tests.ps1 -Elevated            what only an administrator can see: every start as the
#                                                        kernel reports it (watch), and what the capture from
#                                                        boot records (trial). Run from an elevated prompt.
#                                                        Registers nothing: the trace sessions it starts are
#                                                        stopped again within seconds.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$Elevated, [switch]$Keep, [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
if ($Elevated) { Assert-Elevated 'history-tests.ps1 -Elevated' } else { Assert-NotElevated 'history-tests.ps1' }

$tag = "hist$PID"   # on the command line of every test process, so that another suite's are not counted
function Start-Victim([string[]]$Arguments) { return Start-Owned $victim ($Arguments + @('--tag', $tag)) -Window Hidden }

# The files a history is kept in, oldest first; and how much is in them.
function Get-HistoryFiles($Sandbox) { return Get-ChildItem -LiteralPath $Sandbox.History -Filter 'processes-*.tsv' -ErrorAction SilentlyContinue | Sort-Object Name }
function Get-HistorySize($Sandbox) {
    $bytes = 0
    foreach ($file in @(Get-HistoryFiles $Sandbox)) { $bytes += $file.Length }
    return $bytes
}

# A list in JSON as objects (Windows PowerShell hands a list back as one object). Nothing: it does not parse.
function ConvertFrom-JsonList([string]$Text) { try { foreach ($item in (ConvertFrom-Json $Text)) { $item } } catch { } }

# Runs a sandboxed copy for as long as it takes to record a tree of three test processes and a mother
# with three children that live for a moment, and closes it.
function Write-History($Sandbox, [string]$Name) {
    $run = Start-Scripted $Sandbox 'wait:2500;options:;wait:120000' $Name
    $options = @(Wait-LogLines $run.Log '^options:' 1)[0]
    $tree = Start-Victim @('tree', '--depth', '3', '--life', '4')
    Start-Sleep -Milliseconds 1500
    $mother = Start-Victim @('mother', '--count', '3', '--code', '9')
    foreach ($process in $tree, $mother) { if (-not $process.WaitForExit(20000)) { throw 'a test process did not end by itself' } }
    Start-Sleep -Seconds 4   # samples come once a second; the last end has to be seen, looked up and written
    if (-not (Close-Owned $run.Copy)) { throw 'the copy that records did not close when asked' }
    return @{ Options = $options; Tree = $tree.Id }
}

$tests = @{}

# ---------------------------------------------------------------- the History page, drawn off screen
$tests['page'] = {
    $shot = Join-Path $script:Suite.OutDir 'history-page.png'
    $log = Join-Path $script:Suite.OutDir 'history-page.log'
    Remove-Item -LiteralPath $shot, $log -ErrorAction SilentlyContinue
    $steps = "wait:1500;$(Get-ControlStep 'page.history');wait:7000;filter:victim;wait:1500;row:victim.exe;wait:900;state:;key:f5;" +
             "$(Get-ControlStep 'history.mothers');wait:2500;state:"
    $copy = Start-App @('--screenshot', $shot, '--size', '1500x900', '--scale', '1', '--delay', '15000', '--instance-name', $tag, '--do', $steps, '--log', $log)
    Start-Sleep -Milliseconds 3000
    foreach ($i in 1..2) { $null = Start-Victim @('tree', '--depth', '3', '--life', '3'); Start-Sleep -Milliseconds 700 }
    if (-not $copy.WaitForExit(60000)) { throw 'the copy did not finish drawing within a minute' }
    $states = @(Get-LogLines $log '^state:')
    $first = Get-Entry $states 0; $second = Get-Entry $states 1
    Add-Result 'the page lists the test processes, which have ended by now' ($first -match 'mode=timeline listed=(\d+)' -and [int]$Matches[1] -ge 6) $first
    Add-Result 'selecting one opens the pane that says where it came from' ($first -match 'pane=1' -and $first -match 'chain=\S*victim\.exe') $first
    Add-Result 'without administrator rights the page does not claim to see every start' ($first -match 'exact=0') $first
    Add-Result 'the Mothers view finds the program that started others and left' ($second -match 'mode=mothers' -and $second -match 'mothers=([1-9]\d*)') $second
    Add-Result 'the page was drawn' ($copy.ExitCode -eq 0 -and (Test-Picture $shot)) "exit $($copy.ExitCode)"
    Add-StepResult $log
}

# ---------------------------------------------------------------- what a running copy writes down, and what the tw commands make of it
$tests['files'] = {
    $box = New-Sandbox
    # A file from long ago: the copy must clear it away (history is kept for seven days as it comes).
    $null = New-Item -ItemType Directory -Force $box.History
    $oldFile = Join-Path $box.History 'processes-20200101.tsv'
    Set-Content -LiteralPath $oldFile -Value "S`tdead`t1" -Encoding utf8
    (Get-Item -LiteralPath $oldFile).LastWriteTime = [datetime]'2020-01-01'
    $written = Write-History $box 'files'
    Add-Result 'a sandboxed copy keeps its history in files' ($written.Options -match 'historyOnDisk=1 historyDays=7 historyWrites=1') $written.Options
    $files = @(Get-HistoryFiles $box)
    if (-not $files.Count) { throw 'no history file was written' }
    Add-Result 'its history file is there' ($files[-1].Length -gt 1000) (@($files | ForEach-Object { "$($_.Name) $($_.Length)" }) -join ', ')
    Add-Result 'the file that was too old has been cleared away' (-not (Test-Path -LiteralPath $oldFile))
    $starts = @(Get-LogLines $files[-1].FullName "^S`t[0-9a-f]+`t\d+`t\d+`t").Count
    $ends = @(Get-LogLines $files[-1].FullName "^E`t[0-9a-f]+`t").Count
    Add-Result 'the files are plain text, one line per fact' ($starts -and $ends) "$starts starts, $ends ends"

    # What the commands list.
    $rows = @((Invoke-Tw @('history', $tag, '--csv') -Sandbox $box).Lines | Where-Object { $_ -match 'victim\.exe' })
    Add-Result 'tw history lists them from the files, after the program has gone' ($rows.Count -ge 4) "$($rows.Count) rows"
    $short = @((Invoke-Tw @('history', $tag, '--since', '10m', '-n', '2') -Sandbox $box).Lines | Where-Object { $_ -match 'victim\.exe' })
    Add-Result 'tw history takes a time span and a count' ($short.Count -eq 2) "$($short.Count) rows"
    $json = Join-Path $box.Root 'export.json'
    $said = Invoke-Tw @('history', 'export', $json, $tag) -Sandbox $box
    $records = @(ConvertFrom-JsonList "$(Get-Content -LiteralPath $json -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)")
    $victims = @($records | Where-Object { $_.name -eq 'victim.exe' })
    Add-Result 'tw history export writes JSON that parses' ($said.Code -eq 0 -and $victims.Count -ge 4) "$($said.Text.Trim()) $($said.Errors.Trim())"
    $csv = Join-Path $box.Root 'export.csv'
    $said = Invoke-Tw @('history', 'export', $csv, $tag) -Sandbox $box
    $table = @(if (Test-Path -LiteralPath $csv) { Import-Csv -LiteralPath $csv -Encoding UTF8 })
    $whole = $table.Count -gt 0 -and $table.Count -eq $records.Count -and @($table[0].PSObject.Properties.Name) -contains 'command_line'
    Add-Result 'tw history export writes CSV that a spreadsheet reads' $whole "$($table.Count) rows, $($records.Count) in the JSON export"

    # What is known about one process: the last of the tree.
    $deep = @($victims | Where-Object { $_.commandLine -match '--depth 1\b' })
    if ($deep.Count -ne 1) { throw "the last process of the tree is in the history $($deep.Count) times" }
    $deep = $deep[0]
    $known = $deep.user -and $deep.parentPid -gt 0 -and $deep.start -and $deep.end -and $deep.parentStart
    $told = "user '$($deep.user)', parent $($deep.parentPid) of $($deep.parentStart), $($deep.start) to $($deep.end)"
    Add-Result 'a process is recorded with its command line, user, parent and both times' $known $told
    $origin = $deep.origin -eq 'Program' -and $deep.originName -eq 'victim.exe' -and $deep.originDetail -match 'victim\.exe'
    Add-Result 'what started it is named' $origin $deep.originDetail
    $top = @($victims | Where-Object { $_.pid -eq $written.Tree })
    if (-not $top.Count) { throw 'the first process of the tree is not in the history' }
    $expected = (Get-FileHash -LiteralPath $victim -Algorithm SHA256).Hash.ToLowerInvariant()
    Add-Result 'the program file was looked at, and its SHA-256 is the right one' ($top[-1].sha256 -eq $expected) $top[-1].sha256

    # Who started whom.
    $chain = @((Invoke-Tw @('ancestry', "$($deep.pid)") -Sandbox $box).Lines)
    $steps = @($chain | Where-Object { $_ -match 'victim\.exe \(\d+\)' })
    $all = $steps.Count -eq 3 -and ($chain -join ' ') -match 'exited'
    Add-Result 'tw ancestry shows who started whom, though all of them have exited' $all (@($chain | Select-Object -First 6) -join ' | ')
    $indents = @($steps | ForEach-Object { $_.Length - $_.TrimStart().Length })
    $deeper = $indents.Count -eq 3 -and $indents[1] -gt $indents[0] -and $indents[2] -gt $indents[1]
    Add-Result 'each generation is indented under the one that started it' $deeper ($indents -join ', ')
    $groups = @(ConvertFrom-JsonList (Invoke-Tw @('mothers', '--json') -Sandbox $box).Text)
    $mothers = @($groups | Where-Object { $_.name -eq 'victim.exe' -and $_.exits })
    $found = $mothers.Count -gt 0 -and $mothers[0].runs -ge 1 -and @($mothers[0].children).Count -ge 1
    Add-Result 'tw mothers finds the program that started others and left' $found "$($groups.Count) groups, $($mothers.Count) of them ours"

    $said = Invoke-Tw @('history', 'clear', '--yes') -Sandbox $box
    Add-Result 'tw history clear deletes the files' ($said.Code -eq 0 -and @(Get-HistoryFiles $box).Count -eq 0) "$($said.Text.Trim()) $($said.Errors.Trim())"
}

# ---------------------------------------------------------------- the next run starts from the files
$tests['restart'] = {
    $box = New-Sandbox
    $null = Write-History $box 'restart1'
    $before = @((Invoke-Tw @('history', '--csv') -Sandbox $box).Lines).Count
    $run = Start-Scripted $box "wait:2500;$(Get-ControlStep 'page.history');wait:2500;filter:victim;wait:1500;state:;wait:120000" 'restart2'
    $state = @(Wait-LogLines $run.Log '^state:' 1)[0]
    Add-Result 'processes that ended before it started are on its History page' ($state -match 'listed=(\d+)' -and [int]$Matches[1] -ge 4) $state
    Add-Result 'it closes when asked, with exit code 0' ((Close-Owned $run.Copy) -and $run.Copy.ExitCode -eq 0) "exit $($run.Copy.ExitCode)"
    $after = @((Invoke-Tw @('history', '--csv') -Sandbox $box).Lines).Count
    Add-Result 'nothing was lost between runs' ($before -gt 1 -and $after -ge $before) "$before lines before, $after after"
}

# ---------------------------------------------------------------- the settings of the history
$tests['settings'] = {
    $box = New-Sandbox
    $null = Write-History $box 'settings1'   # (so that there are files that could grow)
    $steps = "wait:2500;$(Get-ControlStep 'history.disk');settings:;wait:1200;options:;" +
             "$(Get-ControlStep 'history.days.30');settings:;wait:1000;options:;wait:120000"
    $run = Start-Scripted $box $steps 'settings2'
    $options = @(Wait-LogLines $run.Log '^options:' 2)
    Add-Result 'Keep on disk, switched off: nothing more is written' ($options[0] -match 'historyOnDisk=0' -and $options[0] -match 'historyWrites=0') $options[0]
    Add-Result 'Keep for 30 days: taken at once' ($options[1] -match 'historyDays=30') $options[1]
    Add-StepResult $run.Log
    $size = Get-HistorySize $box
    $null = Start-Victim @('tree', '--depth', '2', '--life', '2')
    Start-Sleep -Seconds 5
    $closed = Close-Owned $run.Copy
    $sizeAfter = Get-HistorySize $box
    Add-Result 'with it off, the files do not grow' ($closed -and $size -gt 0 -and $sizeAfter -eq $size) "$size bytes before, $sizeAfter after"
    $saved = @(Get-LogLines $box.SettingsFile '^(historyOnDisk=0|historyDays=30)$')
    Add-Result 'both choices are in the settings file' ($saved.Count -eq 2) ($saved -join ', ')
    Add-Result 'and running the program has registered no capture from boot by itself' (-not (Test-Path -LiteralPath (Get-SandboxKey $box Machine $autologger)))
}

# ---------------------------------------------------------------- capture from boot: the switch
$autologger = 'SYSTEM\CurrentControlSet\Control\WMI\Autologger'
$tests['boot'] = {   # (in the sandbox it registers under the test key and starts nothing)
    $box = New-Sandbox
    $said = Invoke-Tw @('history', 'boot', 'status') -Sandbox $box
    Add-Result 'as it comes, it is off' ((Get-Entry $said.Lines 0) -match 'is off') (Get-Entry $said.Lines 0)
    $steps = "wait:2500;options:;$(Get-ControlStep 'history.boot');settings:;wait:800;$(Get-ControlStep 'confirm');wait:2500;options:;wait:120000"
    $run = Start-Scripted $box $steps 'boot'
    $options = @(Wait-LogLines $run.Log '^options:' 2)
    $turned = $options[0] -match 'bootCapture=0' -and $options[1] -match 'bootCapture=1'
    Add-Result 'Settings > Process history > Capture from boot asks first, then turns it on' $turned $options[1]
    Add-StepResult $run.Log
    if (-not (Close-Owned $run.Copy)) { throw 'the copy did not close when asked' }

    $ring = Get-SandboxKey $box Machine "$autologger\TaskWardenBoot"
    $kernelRing = Get-SandboxKey $box Machine "$autologger\TaskWardenBootKernel"
    $start = Get-RegistryValue $ring 'Start'; $guid = Get-RegistryValue $ring 'Guid'
    Add-Result 'the boot-time session is registered to start with Windows' ($start -eq 1 -and "$guid" -match '^\{[0-9A-F-]{36}\}$') "Start=$start Guid=$guid"
    $size = Get-RegistryValue $ring 'MaxFileSize'; $mode = Get-RegistryValue $ring 'LogFileMode'
    Add-Result 'its file is a ring of fixed size that carries on over a fast start-up' ($size -eq 16 -and $mode -eq 0x00800002) "MaxFileSize=$size LogFileMode=$mode"
    $provider = "$ring\{22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}"   # Microsoft-Windows-Kernel-Process
    $narrow = (Get-RegistryValue $provider 'Enabled') -eq 1 -and (Get-RegistryValue $provider 'MatchAnyKeyword') -eq 0x10
    Add-Result 'it enables the process provider, for process starts and stops only' $narrow
    $withCommandLines = Test-Path -LiteralPath $kernelRing
    $check = 'the second session records the kernel''s own events (command lines), in system-logger mode'
    if ($withCommandLines -or [Environment]::OSVersion.Version.Build -ge 20348) {
        $mode = Get-RegistryValue $kernelRing 'LogFileMode'
        $keyword = Get-RegistryValue "$kernelRing\{151F55DC-467D-471F-83B5-5F889D46FF66}" 'MatchAnyKeyword'   # the kernel's own process events
        Add-Result $check ($mode -eq 0x02800002 -and $keyword -eq 1) "LogFileMode=$mode"
    } else { Add-Skip $check 'this version of Windows cannot do it: it takes Windows 11 or Windows Server 2022' }
    $said = Invoke-Tw @('history', 'boot', 'status') -Sandbox $box
    $wanted = if ($withCommandLines) { 'is on, with command lines' } else { 'is on' }
    Add-Result 'tw history boot status reports it' ((Get-Entry $said.Lines 0) -match $wanted) (Get-Entry $said.Lines 0)

    $uninstaller = Start-App @('--uninstall') -Sandbox $box
    $done = $uninstaller.WaitForExit(60000)
    $gone = -not (Test-Path -LiteralPath $ring) -and -not (Test-Path -LiteralPath $kernelRing)
    Add-Result 'uninstalling turns it off: nothing of ours stays registered with Windows' ($done -and $gone)
    $said = Invoke-Tw @('history', 'boot', 'on') -Sandbox $box
    Add-Result 'tw history boot on registers it' ($said.Code -eq 0 -and (Get-RegistryValue $ring 'Start') -eq 1) (Get-Entry $said.Lines -1)
    $said = Invoke-Tw @('history', 'boot', 'off') -Sandbox $box
    $gone = -not (Test-Path -LiteralPath $ring) -and -not (Test-Path -LiteralPath $kernelRing)
    Add-Result 'tw history boot off removes it' ($said.Code -eq 0 -and $gone) (Get-Entry $said.Lines -1)
}

# ---------------------------------------------------------------- capture from boot: reading a recording into the history
$tests['import'] = {
    $box = New-Sandbox
    $said = Invoke-Tw @('history', 'boot', 'on') -Sandbox $box
    if ($said.Code -ne 0) { throw "the capture could not be switched on in the sandbox: $($said.Errors)" }
    $recording = "$(Get-RegistryValue (Get-SandboxKey $box Machine "$autologger\TaskWardenBoot") 'FileName')"
    if (-not $recording.StartsWith("$($box.Root)\")) { throw "the recording of a sandboxed capture is not kept in the sandbox, but in '$recording'" }
    $aside = "$recording.importing"
    # A recording nobody can read. The import has to fail, and must not have thrown it away: it is set
    # aside before it is read, and deleted only once the history has what it holds.
    $null = New-Item -ItemType Directory -Force (Split-Path -Parent $recording)
    $damaged = New-Object byte[] 65536
    for ($i = 0; $i -lt $damaged.Length; $i++) { $damaged[$i] = ($i * 7) % 251 }
    [IO.File]::WriteAllBytes($recording, $damaged)
    $expected = (Get-FileHash -LiteralPath $recording).Hash
    $said = Invoke-Tw @('history', 'boot', 'import') -Sandbox $box
    Add-Result 'a recording that cannot be read is reported' ($said.Code -ne 0 -and $said.Errors.Trim()) "exit $($said.Code): $($said.Errors.Trim())"
    $kept = -not (Test-Path -LiteralPath $recording) -and (Test-Path -LiteralPath $aside) -and (Get-FileHash -LiteralPath $aside).Hash -eq $expected
    Add-Result 'and is still there, set aside for the next import' $kept
    $said = Invoke-Tw @('history', 'boot', 'import') -Sandbox $box
    $letGo = $said.Errors.Trim() -and -not (Test-Path -LiteralPath $aside)
    Add-Result 'a second failure lets it go, so that it cannot stand in the way of every later one' $letGo $said.Errors.Trim()
    $said = Invoke-Tw @('history', 'boot', 'import') -Sandbox $box
    Add-Result 'after that an import with nothing to read succeeds' ($said.Code -eq 0) "exit $($said.Code): $($said.Text.Trim()) $($said.Errors.Trim())"
}

# ---------------------------------------------------------------- as administrator: every start, as the kernel reports it
$elevatedTests = @{}
$elevatedTests['watch'] = {
    if ($traceTaken) { Add-Skip 'every process start is reported by the kernel' $traceTaken; return }
    $out = Join-Path $script:Suite.Profile 'watch.txt'
    $watch = Start-Owned $tool @('history', '--watch', '--seconds', '14', '--out', $out) -Window Hidden
    if (-not (Wait-Until { @(Get-LogLines $out).Count -ge 1 } 10)) { throw 'the watch did not begin' }
    Start-Sleep -Seconds 3   # (what runs when it takes its first look is not news to it)
    $null = Start-Victim @('mother', '--count', '4', '--code', '9')
    $ended = $watch.WaitForExit(40000)
    $text = @(Get-LogLines $out)
    Add-Result 'the watch ends when its time is up' ($ended -and $watch.ExitCode -eq 0)
    Add-Result 'it says every start is reported by the kernel' ((Get-Entry $text 0) -match 'reported by the kernel') (Get-Entry $text 0)
    $starts = @($text | Where-Object { $_ -match '^\+ .*victim\.exe.*\bblink\b' -and $_ -match "$tag\b" })
    Add-Result 'processes that lived for a few milliseconds are all there' ($starts.Count -eq 4) "$($starts.Count) of 4"
    $ids = @($starts | ForEach-Object { if ($_ -match '(\d+)\s+victim\.exe') { $Matches[1] } })
    $ends = @($text | Where-Object { $_ -match '^- .*?(\d+)\s+victim\.exe.*exit code 9\b' -and $ids -contains $Matches[1] })
    Add-Result 'each with its exit code' ($ends.Count -eq 4) "$($ends.Count) of 4"
    $named = @($starts | Where-Object { $_ -match 'Program: victim\.exe' })
    Add-Result 'and named as started by the mother' ($named.Count -eq 4) (Get-Entry $starts 0)
}

# ---------------------------------------------------------------- as administrator: what the capture from boot records
$elevatedTests['trial'] = {   # sessions made the same way, run for a few seconds, registered nowhere
    $out = Join-Path $script:Suite.Profile 'trial.txt'
    $trial = Start-Owned $tool @('history', 'boot', 'trial', '--seconds', '8', '--out', $out) -Window Hidden
    Start-Sleep -Seconds 3
    $mother = Start-Victim @('mother', '--count', '3', '--code', '5')
    $ended = $trial.WaitForExit(60000)
    # kind, time, id, parent id, creator id, exit code, name, path, account, command line
    $rows = @(Get-LogLines $out | ForEach-Object { , ($_ -split "`t") } | Where-Object { $_.Count -ge 10 })
    $starts = @($rows | Where-Object { $_[0] -eq 'start' -and $_[9] -match '\bblink\b' -and $_[9] -match "$tag\b" })
    Add-Result 'the trial finishes and reads its own trace back' ($ended -and $trial.ExitCode -eq 0 -and $rows.Count -gt 0) "exit $($trial.ExitCode), $($rows.Count) events"
    Add-Result 'every short-lived process is in it, once' ($starts.Count -eq 3) "$($starts.Count) of 3"
    $full = @($starts | Where-Object { $_[7] -eq $victim })
    Add-Result 'with the full path of its program (from the process provider)' ($full.Count -eq 3) "$($full.Count) of 3"
    $whole = @($starts | Where-Object { $_[9] -match '--code 5\b' -and $_[8] -match '^S-1-' })
    Add-Result 'with its command line and account (from the kernel''s own events)' ($whole.Count -eq 3) "$($whole.Count) of 3"
    $ours = @($starts | Where-Object { [int]$_[3] -eq $mother.Id -and [int]$_[4] -eq $mother.Id })
    Add-Result 'with the process that created it' ($ours.Count -eq 3) "$($ours.Count) of 3"
    $ids = @($starts | ForEach-Object { $_[2] })
    $ends = @($rows | Where-Object { $_[0] -eq 'end' -and $ids -contains $_[2] -and $_[5] -eq '5' })
    Add-Result 'and each end once, with the exit code' ($ends.Count -eq 3) "$($ends.Count) ends"
}

$titles = @{
    page = 'the History page (a test copy drawn off screen)'; files = 'what a running copy writes down, and what the tw commands make of it'
    restart = 'the next run starts from the files'; settings = 'the settings of the history'
    boot = 'capture from boot: the switch (in the sandbox it registers under the test key and starts nothing)'
    import = 'capture from boot: a recording that cannot be read is not lost at once'
    watch = 'as administrator: every start, as the kernel reports it'
    trial = 'as administrator: what the capture from boot records (sessions made the same way, for a few seconds, registered nowhere)'
}

$code = 1
try {
    $groups = if ($Elevated) { @('watch', 'trial') } else { @('page', 'files', 'restart', 'settings', 'boot', 'import') }
    if ($Elevated) { $tests = $elevatedTests }
    $chosen = @(Select-Groups $Only $groups $groups)
    Open-Suite -Name 'history' -OutDir $OutDir -Keep:$Keep
    $tool = Get-BuiltProgram $ShippedToolFile
    $victim = Build-Helper 'victim'
    $sessionsBefore = @(if ($Elevated) { Get-TraceSessions })
    $traceTaken = Get-TraceObstacle $sessionsBefore
    foreach ($group in $groups) { if ($chosen -contains $group) { Invoke-Section $titles[$group] $tests[$group] } }
    if ($Elevated) {
        ''
        $left = @(Get-TraceSessions | Where-Object { $sessionsBefore -notcontains $_ })
        Add-Result 'no trace session is left running' ($left.Count -eq 0) ($left -join ', ')
    }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
