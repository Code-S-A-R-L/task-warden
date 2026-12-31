# Part of rescue-tests.ps1, which dot-sources it: the rescue console, the last resort. (Of the tw.exe that
# is handed out: nothing here needs a sandbox.)
Set-StrictMode -Version Latest
if (-not (Get-Command Invoke-Section -ErrorAction SilentlyContinue)) { throw 'this is a part of tools\tests\rescue-tests.ps1: run that' }

function Get-ListedCount([string]$Screen) { return [regex]::Matches($Screen, '(?m)^\s*\d+\s+\S').Count }
# The process ids of the listed rows, from the top.
function Get-ListedIds([string]$Screen) { return @([regex]::Matches($Screen, '(?m)^\s*(\d+)\s+\S') | ForEach-Object { [int]$_.Groups[1].Value }) }
# The listed rows, from the top: Id, and Bytes, the memory as the screen shows it.
function Get-ListedRows([string]$Screen) {
    $units = @{ B = 1; KB = 1KB; MB = 1MB; GB = 1GB; TB = 1TB }
    foreach ($row in [regex]::Matches($Screen, '(?m)^\s*(\d+)\s+\S.*?\s[\d.]+\s+([\d.]+) (B|KB|MB|GB|TB)\s+\d+\s+\d+')) {
        [pscustomobject]@{ Id = [int]$row.Groups[1].Value; Bytes = [double]$row.Groups[2].Value * $units[$row.Groups[3].Value] }
    }
}
# Are these rows, ten of them at least, in order by that figure: rising, or falling? (Equal ones are in order.)
function Test-Ordered($Rows, [string]$By, [switch]$Falling) {
    $values = @($Rows | ForEach-Object { $_.$By })
    if ($values.Count -lt 10) { return $false }
    for ($i = 1; $i -lt $values.Count; $i++) {
        if ($Falling -and $values[$i] -gt $values[$i - 1]) { return $false }
        if (-not $Falling -and $values[$i] -lt $values[$i - 1]) { return $false }
    }
    return $true
}
# The console itself: tw rescue-console in a console window of its own.
$tests['console'] = {
    $consoleHost = Start-Owned (Join-Path ([Environment]::GetFolderPath('System')) 'conhost.exe') @($tool, 'rescue-console') -Window Minimized
    $up = Wait-Until { @(Get-OwnedProcesses $ShippedToolFile).Count -gt 0 } 10
    if (-not $up) { throw "tw rescue-console did not start in a console window (console host ended: $($consoleHost.HasExited))" }
    $console = @(Get-OwnedProcesses $ShippedToolFile)[0]
    $screen = Read-Console $console 'expect:Task Warden rescue console|wait:300' 'rescue-console1'
    $listed = Get-ListedCount $screen
    Add-Result 'it shows the process list' ($screen -match 'Task Warden rescue console' -and $listed -ge 10) "$listed processes on the screen"
    $screen = Read-Console $console "F|expect:Show only|text:$($console.Id)|ENTER|wait:400" 'rescue-console2'
    $told = Get-Entry @($screen -split '\r?\n' | Where-Object { $_ -match 'Showing' }) 0
    Add-Result 'it filters by process id' ($told -match 'Showing 1 of' -and $screen -match 'tw\.exe') $told.Trim()
    $screen = Read-Console $console 'ESC|M|wait:300|DOWN|DOWN|wait:200' 'rescue-console3'
    Add-Result 'it sorts by memory' ($screen -match 'MEMORY v' -and (Get-ListedCount $screen) -ge 10)
    # Shift with a sort key turns the order round, and the heading says which way it is. (The screen shows
    # the part of the list around the selected process, so it is the order of the rows shown that is looked at.)
    $falling = Test-Ordered (Get-ListedRows $screen) 'Bytes' -Falling
    Add-Result 'M lists the largest first' $falling "$(@(Get-ListedRows $screen).Count) rows on the screen"
    $screen = Read-Console $console 'shift:M|wait:300' 'rescue-console3a'
    Add-Result 'Shift+M lists the smallest first' ($screen -match 'MEMORY \^' -and (Test-Ordered (Get-ListedRows $screen) 'Bytes')) "$(@(Get-ListedRows $screen).Count) rows on the screen"
    $screen = Read-Console $console 'shift:P|wait:300' 'rescue-console3b'
    Add-Result 'Shift+P lists the highest process id first' ($screen -match 'PID v' -and (Test-Ordered (Get-ListedRows $screen) 'Id' -Falling)) "$((Get-ListedIds $screen | Select-Object -First 4) -join ', ') ..."
    $screen = Read-Console $console 'P|wait:300' 'rescue-console3c'
    # (After a sort key the list is shown from its top, wherever the selected process was: the lowest id is that of System.)
    Add-Result 'P alone lists the lowest first again, from the top of the list' ($screen -match 'PID \^' -and (Test-Ordered (Get-ListedRows $screen) 'Id') -and (Get-Entry @(Get-ListedIds $screen) 0) -eq 4) "$((Get-ListedIds $screen | Select-Object -First 4) -join ', ') ..."
    $screen = Read-Console $console 'M|wait:300' 'rescue-console3d'
    # Text that arrives while no line is being typed must not be taken for commands (K ends, S suspends, Q quits).
    $screen = Read-Console $console 'text:kysq|wait:300' 'rescue-console4'
    $calm = -not $console.Process.HasExited -and $screen -match 'MEMORY v' -and $screen -notmatch 'Y = yes'
    Add-Result 'text without keys does nothing to it' $calm
    $null = Read-Console $console 'Q' 'rescue-console5'
    Add-Result 'it quits on Q' ($console.Process.WaitForExit(3000) -and $console.Process.ExitCode -eq 0)
}

# What the console's K and T keys do, without pressing keys in a console: "tw kill --kernel-only <pid>"
# runs the same code for one process given by its id. Only test programs started here are ended. (Their
# numbers are theirs while this script holds them open: see ProcessJob in testlib.cs.)
$tests['console-end'] = {
    $target = Start-Owned $victim @('hang', '--life', '40', '--tag', "ce$PID") -Window Hidden
    Start-Sleep -Milliseconds 800
    if ($target.HasExited) { throw 'the test program ended before it could be ended' }
    $said = Invoke-Program $tool @('kill', '--kernel-only', "$($target.Id)")
    Add-Result 'it ends a process (the code behind K)' ($said.Code -eq 0 -and $target.WaitForExit(3000)) "exit $($said.Code): $($said.Text.Trim())"

    $tag = "ct$PID"
    $target = Start-Owned $victim @('tree', '--depth', '3', '--life', '40', '--tag', $tag) -Window Hidden
    $up = Wait-Until { @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count -eq 3 } 10
    if (-not $up -or $target.HasExited) { throw 'the test tree of three processes did not come up' }
    $said = Invoke-Program $tool @('kill', "$($target.Id)", '--tree', '--kernel-only')   # (the order of the words makes no difference)
    $gone = Wait-Until { @(Get-OwnedProcesses 'victim.exe' "--tag $tag\b").Count -eq 0 } 3
    Add-Result 'it ends a process with everything it started (the code behind T)' ($said.Code -eq 0 -and $gone) "exit $($said.Code): $($said.Text.Trim())"

    $nobody = '999999'   # (Windows gives out multiples of four: no process has this number)
    $said = Invoke-Program $tool @('kill', '--kernel-only', $nobody)
    Add-Result 'it says so when the process does not exist' ($said.Code -eq 2 -and $said.Errors -match $nobody) "exit $($said.Code): $($said.Errors.Trim())"

    # Processes Windows cannot run without. A dry run only: it reports what would happen and ends nothing.
    $vital = @(@{ name = 'System'; id = 4 })
    foreach ($name in 'csrss', 'lsass', 'services', 'wininit', 'smss') {
        $found = @(Get-Process -Name $name -ErrorAction SilentlyContinue)
        if ($found.Count) { $vital += @{ name = $name; id = $found[0].Id } }
    }
    $wrong = @()
    foreach ($process in $vital) {
        $said = Invoke-Program $tool @('kill', '--kernel-only', "$($process.id)", '--dry-run')
        if ($said.Code -eq 0 -or $said.Errors -notmatch 'left alone') { $wrong += "$($process.name): exit $($said.Code) $($said.Text.Trim()) $($said.Errors.Trim())" }
    }
    $told = if ($wrong.Count) { $wrong -join '; ' } else { "asked about $(@($vital | ForEach-Object { $_.name }) -join ', ')" }
    Add-Result 'it leaves the processes Windows cannot run without alone (a dry run)' ($vital.Count -ge 5 -and $wrong.Count -eq 0) $told

    # A program that only calls itself like one of them gets no such protection. (This one is our own
    # test program under another name, and is addressed by its number.)
    $check = 'a program that is called lsass.exe and is not Windows'' own is ended like any other'
    $namesake = Join-Path (New-TestFolder 'namesake') 'lsass.exe'
    $target = $null
    try {
        Copy-Item -LiteralPath $victim -Destination $namesake
        $target = Start-Owned $namesake @('tree', '--depth', '1', '--life', '30', '--tag', "cn$PID") -Window Hidden
        Start-Sleep -Milliseconds 800
    } catch { Add-Note "it could not be started: $($_.Exception.Message)" }
    if (-not $target -or $target.HasExited -or -not (Test-Path -LiteralPath $namesake)) {
        Add-Skip $check 'the copy under that name did not run or did not stay: a virus scanner may well object to the name'
    } else {
        $said = Invoke-Program $tool @('kill', '--kernel-only', "$($target.Id)")
        Add-Result $check ($said.Code -eq 0 -and $target.WaitForExit(3000)) "exit $($said.Code): $("$($said.Text) $($said.Errors)".Trim())"
    }

    # What is asked of an ordinary program, and changes nothing on it.
    $control = Start-Owned $victim @('tree', '--depth', '1', '--life', '30', '--tag', "cd$PID") -Window Hidden
    Start-Sleep -Milliseconds 500
    $harmless = @(
        @{ what = 'while a dry run on an ordinary program says it would be ended, and ends nothing'; words = @('kill', '--kernel-only', "$($control.Id)", '--dry-run'); code = 0; says = '\S' }
        @{ what = 'so does its older spelling, tw rescue --end'; words = @('rescue', '--end', "$($control.Id)", '--dry-run'); code = 0; says = '\S' }
        @{ what = 'and tw kill without --kernel-only'; words = @('kill', "$($control.Id)", '--dry-run'); code = 0; says = "would end .*\b$($control.Id)\b" }
        @{ what = 'a misspelt switch ends nothing'; words = @('kill', '--kernel-only', "$($control.Id)", '--dryrun'); code = 2; says = '--dryrun' }
        @{ what = 'a name instead of a number is refused, and nothing is ended'; words = @('kill', '--kernel-only', 'victim'); code = 2; says = 'number of a process' }
    )
    foreach ($case in $harmless) {
        $said = Invoke-Program $tool $case.words
        $right = $said.Code -eq $case.code -and $(if ($case.code) { $said.Errors } else { $said.Text }) -match $case.says -and "$($said.Text)$($said.Errors)" -notmatch 'left alone'
        Add-Result $case.what ($right -and -not $control.HasExited) "exit $($said.Code): $("$($said.Text) $($said.Errors)".Trim())"
    }
}
