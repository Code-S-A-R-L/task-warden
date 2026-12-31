# Part of rescue-tests.ps1, which dot-sources it: ending programs that resist. Drawn off screen.
#
# This is the one place where a test chooses "End task" for real, in a copy that shows every process
# of this machine. So every such step comes right after the step "expect-selected:<process id>": the
# copy itself makes sure that exactly this process is selected, and nothing beside it. If it is not, the
# rest of the script is dropped and the copy ends with a code that says so. ("aim" tries that first,
# between two test programs.)
Set-StrictMode -Version Latest
if (-not (Get-Command Invoke-Section -ErrorAction SilentlyContinue)) { throw 'this is a part of tools\tests\rescue-tests.ps1: run that' }

$stepMissed = 5   # what a copy ends with when a step did not find what it names (kStepMissed in src\hooks\app_script.h)

# Has a copy of the program select one of our test programs, make sure that $Expected is what is
# selected then, and carry out the steps. Returns @{ Code = its exit code; Log = where it says what it did }.
function Start-EndWith([string]$Name, $Target, $Expected, [string]$Steps) {
    foreach ($process in $Target, $Expected) { if ($process.HasExited) { throw 'the test program ended before it could be ended' } }
    $picture = Join-Path $script:Suite.OutDir "$Name.png"; $log = Join-Path $script:Suite.OutDir "$Name.log"
    Remove-Item -LiteralPath $picture, $log -ErrorAction SilentlyContinue
    $all = "wait:2500;select:$($Target.Id);wait:400;state:;expect-selected:$($Expected.Id);$Steps;wait:1800"
    $copy = Start-App @('--screenshot', $picture, '--size', '1100x700', '--scale', '1', '--theme', 'dark', '--mode', 'tree', '--delay', '500', '--do', $all, '--log', $log)
    if (-not $copy.WaitForExit(60000)) { Stop-Owned $copy; throw 'the copy was not done after a minute' }
    return @{ Code = $copy.ExitCode; Log = $log }
}
# The same for a program that is really to be ended.
function Invoke-EndWith([string]$Name, $Target, [string]$Steps) {
    $run = Start-EndWith $Name $Target $Target $Steps
    $aimed = Get-Entry @(Get-LogLines $run.Log '^expect-selected ') 0
    if ($aimed -ne "expect-selected $($Target.Id) -> ok") {
        throw "the test program was not what was selected, so the copy ended nothing (exit $($run.Code)): $(Get-Entry @(Get-LogLines $run.Log '^(state|select)') -1)"
    }
    $said = Get-Entry @(Get-LogLines $run.Log 'toast|\bEnded\b|Could not') -1
    Add-Result 'the copy aimed at the test program alone, carried out its script and ended normally' ($run.Code -eq 0) "exit $($run.Code); $said"
    Add-StepResult $run.Log
}
# Ends it with everything it started, and says yes to the question that comes first. (Its button names how
# many processes that are. When it is not as many as there should be, the script goes no further.)
function Invoke-EndTreeWith([string]$Name, $Target) {
    $sure = Get-ControlStep 'confirm' -Step 'expect-says' -Value "End $(Get-TreeSize $Target) processes"
    Invoke-EndWith $Name $Target "$(Get-ControlStep 'process.endtree');key:apps;wait:500;$sure;$(Get-ControlStep 'confirm')"
}
# How many processes there are in the tree under one of ours, itself included. (The console host
# Windows gives a console program is one of them.)
function Get-TreeSize($Root) {
    $rows = @(Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, CreationDate)
    $tree = @($rows | Where-Object { $_.ProcessId -eq $Root.Id })
    for ($i = 0; $i -lt $tree.Count; $i++) {
        # (A process older than the one its parent number names now was started by an earlier owner of that number.)
        $tree += @($rows | Where-Object { $_.ParentProcessId -eq $tree[$i].ProcessId -and $_.ProcessId -ne $_.ParentProcessId -and $_.CreationDate -ge $tree[$i].CreationDate })
    }
    return $tree.Count
}

$tests['kill-aim'] = {   # what keeps the tests below, and any script, from ending the wrong program
    $selected = Start-Owned $victim @('tree', '--depth', '1', '--life', '60', '--tag', "ka$PID") -Window Hidden
    $other = Start-Owned $victim @('tree', '--depth', '1', '--life', '60', '--tag', "kb$PID") -Window Hidden
    Start-Sleep -Milliseconds 800
    $run = Start-EndWith 'kill_aim' $selected $other "log:going on;$(Get-ControlStep 'process.end');key:apps"
    Set-StepsJudged $run.Log   # (one of these steps is meant to fail)
    $noticed = @(Get-LogLines $run.Log "^expect-selected $($other.Id) -> FAILED").Count -eq 1
    $stopped = @(Get-LogLines $run.Log '^(going on|menu choice)').Count -eq 0
    Add-Result 'a script that finds another program selected than it expects goes no further' ($noticed -and $stopped) (Get-Entry @(Get-LogLines $run.Log '^expect-selected ') 0)
    Add-Result 'the copy ends with the code for that' ($run.Code -eq $stepMissed) "exit $($run.Code)"
    Add-Result 'and neither program was ended' (-not $selected.HasExited -and -not $other.HasExited)
}

$tests['kill-stubborn'] = {   # a process whose access list denies everybody the right to end it
    $target = Start-Owned $victim @('stubborn', '--life', '60', '--tag', "ks$PID") -Window Hidden
    Start-Sleep -Milliseconds 800
    # The ordinary way, on our own test process: must be refused. (A fresh look at it: the object from
    # its start carries a handle from before it locked itself. The number is its own while that is open.)
    $refused = $false
    try { [Diagnostics.Process]::GetProcessById($target.Id).Kill() } catch { $refused = $true }
    Start-Sleep -Milliseconds 300
    if (-not $refused -or $target.HasExited) { throw 'the test program does not refuse to be ended, so ending it would prove nothing' }
    Invoke-EndWith 'kill_stubborn' $target "$(Get-ControlStep 'process.end');key:apps"
    Add-Result 'it ends a process that denies its own user the right to end it' ($target.WaitForExit(3000))
}

$tests['kill-tree'] = {   # a process with everything it started
    $tag = "kt$PID"
    $target = Start-Owned $victim @('tree', '--depth', '3', '--life', '60', '--tag', $tag) -Window Hidden
    if (-not (Wait-Until { @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count -eq 3 } 10)) { throw 'the test tree of three processes did not come up' }
    Invoke-EndTreeWith 'kill_tree' $target
    $gone = Wait-Until { @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count -eq 0 } 3
    Add-Result 'it ends a process together with everything it started' $gone "$(@(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count) of 3 left"
}

$tests['kill-twins'] = {   # two processes that restart each other whenever one of them ends
    $tag = "kw$PID"
    $target = Start-Owned $victim @('twins', '--life', '60', '--tag', $tag) -Window Hidden
    if (-not (Wait-Until { @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count -eq 2 } 10)) { throw 'the two test programs did not come up' }
    Invoke-EndTreeWith 'kill_twins' $target
    Start-Sleep -Seconds 2   # time for a survivor to bring its partner back, if there were one
    $left = @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count
    Add-Result 'it ends two processes that restart each other, and neither comes back' ($left -eq 0) "$left left"
    # (Should they survive, the end of this section ends both at once: see ProcessJob in testlib.cs.)
}
