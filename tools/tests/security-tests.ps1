# Tests the hardening: what the program refuses to be talked into.
#
# What is looked at is the program that is handed out, wherever its own file has to answer: how it is
# built, which DLLs it loads, what it does when Windows starts it for Task Manager, whom it reports to.
# What needs a sandbox is done by the test program (taskwarden-test.exe), and says so below.
#
# The ordinary groups run without administrator rights, in folders of their own under build\tests\out
# and with a sandbox (--sandbox) for anything that would change the registry. Nothing real is changed,
# and the prompt this is started from keeps its PATH, its variables and its location: what the test
# copies need goes into their own environment. Windows of test copies show for some seconds each; the
# one of "standin" comes to the front, as a task manager that was called for does. (While a copy of your
# own is running that part is skipped: a second one would call that to the front.)
#
#   .\tools\tests\security-tests.ps1                     the groups that need no rights
#   .\tools\tests\security-tests.ps1 -Only pipe,links    built | planted | standin | pipe | links | exports
#   .\tools\tests\security-tests.ps1 -Elevated           what only shows with administrator rights: that an
#                                                        elevated copy takes no test switches, writes to no
#                                                        path named on its command line, and does not let the
#                                                        environment choose its folders. Run from an elevated
#                                                        prompt. It reads the real settings folder (an elevated
#                                                        copy uses no other) and changes nothing: every command
#                                                        in it is one that would do no harm if it were carried
#                                                        out. What it read is not printed. That it follows no
#                                                        link of an ordinary program is tried in a scratch folder,
#                                                        which elevated-tests.ps1 makes and names (-LinkFolder).
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$Elevated, [string]$LinkFolder = '', [switch]$Keep, [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
if ($Elevated) { Assert-Elevated 'security-tests.ps1 -Elevated' } else { Assert-NotElevated 'security-tests.ps1' }

# The value the registration of the stand-in has in a sandbox (what Windows would run for Task Manager).
$standInKey = 'SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\taskmgr.exe'
function Get-StandIn($Sandbox) { return "$(Get-RegistryValue (Get-SandboxKey $Sandbox Machine $standInKey) 'Debugger')" }

# Waits for a window program that was started to do something and end; returns its exit code, -1 for one
# that did not end.
function Complete-App($Run, [int]$WaitSeconds = 60) {
    if ($Run.WaitForExit($WaitSeconds * 1000)) { return $Run.ExitCode }
    Stop-Owned $Run
    return -1
}
# The test program does so in a sandbox; the one that is handed out only with switches that change nothing.
function Invoke-App($Sandbox, [string[]]$Switches) { return Complete-App (Start-App $Switches -Sandbox $Sandbox -Window Hidden) }
function Invoke-ShippedApp([string[]]$Switches) { return Complete-App (Start-ShippedApp $Switches -Window Hidden) }

$tests = @{}

# ---------------------------------------------------------------- what the programs are built with
# The functions the programs may need in order to start, by DLL: a list kept by hand, see there.
function Read-KernelFunctions {
    $listed = @{}; $library = ''
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $PSScriptRoot 'kernel-functions.txt'))) {
        if ($line -match '^\s*(#|$)') { continue }
        if ($line -match '^\[(\S+)\]\s*$') { $library = $Matches[1]; $listed[$library] = @(); continue }
        if (-not $library) { throw "kernel-functions.txt: '$line' stands under no DLL" }
        $listed[$library] += @($line.Trim() -split '\s+')
    }
    return $listed
}
# What the headers of a program file have to say about it, by what that means.
$signs = [ordered]@{
    'addresses are randomised (64-bit range) and data cannot be executed' = 'High Entropy Virtual Addresses', 'Dynamic base', 'NX compatible'
    'control-flow guard, checked exception continuation, shadow-stack compatible' = 'CF instrumented', 'EH Continuation table present', 'CET compatible'
    'DLLs in its import table are looked for in System32 only' = , '0800 Dependent Load Flag'
}
function Read-Headers([string]$Path) {
    $dump = Invoke-MsvcTool 'dumpbin.exe' @('/nologo', '/headers', '/loadconfig', $Path)
    if ($dump.Code -ne 0) { throw "dumpbin could not read $(Split-Path -Leaf $Path): $($dump.Text)" }
    return $dump.Text
}
$tests['built'] = {
    $foundation = @('ntdll.dll', 'kernel32.dll')
    $listed = Read-KernelFunctions
    $needed = @()
    foreach ($path in $app, $tool) {
        $name = Split-Path -Leaf $path
        $headers = Read-Headers $path
        foreach ($check in $signs.Keys) {
            $missing = @($signs[$check] | Where-Object { $headers -notmatch $_ })
            Add-Result "${name}: $check" ($missing.Count -eq 0) $(if ($missing.Count) { "not there: $($missing -join ', ')" } else { '' })
        }
        $imports = Get-ProgramImports $path   # (an error when dumpbin lists none: that would look like needing nothing)
        $others = @($imports.Hard | Where-Object { $foundation -notcontains $_ })
        Add-Result "${name}: needs only ntdll and kernel32 to start" ($others.Count -eq 0) "linked to $($imports.Hard -join ', ')"
        $late = $imports.Delayed.Count -gt 0 -and @($imports.Delayed | Where-Object { $foundation -contains $_ }).Count -eq 0
        Add-Result "${name}: everything else is loaded when it is first used" $late "$($imports.Delayed.Count) DLLs: $($imports.Delayed -join ', ')"
        # A function that this Windows has and an older one lacks would keep the program from starting there.
        $functions = @(foreach ($library in $foundation) { if ($imports.Functions.ContainsKey($library)) { $imports.Functions[$library] | ForEach-Object { "$library $_" } } })
        $needed += $functions
        $new = @($functions | Where-Object { $from, $called = $_ -split ' ', 2; $listed[$from] -cnotcontains $called })
        $told = if ($new.Count) { "not in tools\tests\kernel-functions.txt: $($new -join ', '). See there what to do" } else { "$($functions.Count) functions" }
        Add-Result "${name}: every function it needs in order to start is known to be in Windows 10 version 1809" ($functions.Count -ge 50 -and -not $new.Count) $told
    }
    $idle = @(foreach ($library in $foundation) { $listed[$library] | Where-Object { $needed -cnotcontains "$library $_" } })
    if ($idle.Count) { Add-Note "in kernel-functions.txt, and needed by neither program any more: $($idle -join ', ')" }
    # What the other suites find out about the test programs holds for these two as long as they are built alike.
    foreach ($pair in @($app, $testApp), @($tool, $testTool)) {
        $names = @($pair | ForEach-Object { Split-Path -Leaf $_ })
        $headers = @($pair | ForEach-Object { Read-Headers $_ })
        $all = @($signs.Values | ForEach-Object { $_ }) + 'size of stack reserve', 'size of stack commit', 'subsystem \('
        $differ = @(foreach ($sign in $all) {
                $lines = @($headers | ForEach-Object { if ($_ -match "(?m)^.*$sign.*`$") { $Matches[0].Trim() } else { 'not there' } })
                if ($lines[0] -ne $lines[1]) { "$sign ($($lines -join '; '))" }
            })
        $hard = @($pair | ForEach-Object { @((Get-ProgramImports $_).Hard | Sort-Object) -join ', ' })
        if ($hard[0] -ne $hard[1]) { $differ += "needed to start: $($hard -join '; ')" }
        Add-Result "$($names[1]), which other suites drive, is built the way $($names[0]) is" ($differ.Count -eq 0) ($differ -join '; ')
    }
    # What a program can only ask Windows for once it runs. (With administrator rights it asks for one more.)
    $said = Get-Entry @((Invoke-Tw @('version')).Lines | Where-Object { $_ -match '^\s*protections\b' }) 0
    Add-Result 'every protection a running copy asks Windows for is in force' ($said -match '\ball ([1-9]\d*) in force') "$said".Trim()
}

# ---------------------------------------------------------------- DLLs planted beside the program, in the current folder and on the PATH
# The names of DLLs a program can ask for: what it is linked to, and every name of the form x.dll
# written in its file (the ones it loads by name, and the ones its libraries load).
function Get-DllNames([string]$Path) {
    $imports = Get-ProgramImports $Path
    $names = @($imports.Hard) + @($imports.Delayed)
    $bytes = [IO.File]::ReadAllBytes($Path)
    $wide = [Text.Encoding]::Unicode
    # (Wide text can begin at an odd place in the file as well as at an even one.)
    foreach ($text in [Text.Encoding]::ASCII.GetString($bytes), $wide.GetString($bytes), $wide.GetString($bytes, 1, $bytes.Length - 1)) {
        foreach ($match in [regex]::Matches($text, '(?i)(?<![\w.\\-])[a-z][a-z0-9_.-]{1,40}\.dll(?!\w)')) { $names += $match.Value.ToLowerInvariant() }
    }
    return $names | Sort-Object -Unique
}
# Everything that makes the window program load something: its pages, one copy for each, since the program
# that is handed out follows no script. The list of processes shows the details of this script's own.
$pageSwitches = @(foreach ($page in 'Performance', 'Network', 'Services', 'Startup', 'History', 'Events', 'Counters', 'Find') { , @('--page', $page) }) +
                , @('--page', 'Processes', '--select', "$PID", '--details', 'Modules')
# Shows them one after the other, in windows that are not activated, and watches which DLLs the program
# loads, and from where (name -> path, added to $Loaded). Returns what was wrong, a line for each page, or
# nothing. (Asking what locks a file, and writing a dump, are the command line tool's part.)
function Watch-Pages([string]$Program, [string]$PictureFolder, [hashtable]$Loaded, [hashtable]$Environment = @{}, [string]$Folder = '') {
    foreach ($switches in $pageSwitches) {
        $page = $switches[1]
        $copy = Start-ShippedApp (@('--new-instance', '--no-activate') + $switches) -Program $Program -Environment $Environment -Folder $Folder
        $window = Wait-MainWindow $copy
        foreach ($look in 1..12) {   # (for some four seconds, which is what the slowest page takes for its first list)
            Start-Sleep -Milliseconds 300
            # (A program that is loading or ending something just now cannot be asked. It is asked again.)
            try { foreach ($module in $copy.Modules) { $Loaded[$module.ModuleName.ToLowerInvariant()] = $module.FileName } } catch { }
            $copy.Refresh()
        }
        if ($copy.HasExited) { '{0}: it ended with code 0x{1:X}' -f $page, $copy.ExitCode; continue }
        $picture = Join-Path $PictureFolder "$page.png"
        $why = ''
        try { Save-WindowPicture $window $picture } catch { $why = $_.Exception.Message }
        if ($why -or -not (Test-Picture $picture)) { "${page}: no picture, or an empty one. $why" }
        if (-not (Close-Owned $copy) -or $copy.ExitCode -ne 0) { '{0}: asked to close, it ended with code 0x{1:X}' -f $page, $copy.ExitCode }
    }
}
$tests['planted'] = {
    $stage = New-TestFolder 'planted'
    $marks = New-TestFolder 'marks'
    $box = New-Sandbox
    # First without anything planted: every DLL the pages really make it load is planted afterwards.
    $before = @{}
    $wrong = @(Watch-Pages $app $box.Root $before)
    if ($wrong.Count) { throw "the pages do not work even with nothing planted: $($wrong -join '; ')" }
    $seen = @($before.Keys | Where-Object { $_ -like '*.dll' })
    $names = @(@(Get-DllNames $app) + @(Get-DllNames $tool) + $seen | Sort-Object -Unique |
        Where-Object { $_ -notin 'ntdll.dll', 'kernel32.dll', 'kernelbase.dll' })   # (mapped before any program has a say)
    Copy-Item -LiteralPath $app, $tool, $testTool -Destination $stage
    foreach ($name in $names) { Copy-Item -LiteralPath $planted -Destination (Join-Path $stage $name) }
    $environment = @{ TW_PLANTED_MARK = $marks; PATH = "$stage;$env:PATH" }   # on the PATH as well, and as the current folder

    $after = @{}
    $wrong = @(Watch-Pages (Join-Path $stage $ShippedAppFile) $box.Root $after $environment $stage)
    Add-Result 'the window program runs from that folder and draws its pages' ($wrong.Count -eq 0) "$($pageSwitches.Count) pages. $($wrong -join '; ')"
    # (That the tour got there at all: the libraries behind the features are loaded, and from System32.)
    $system = [Environment]::GetFolderPath('System') + '\'
    $wanted = @((Get-ProgramImports $app).Delayed | Where-Object { $before.ContainsKey($_) })
    $wrong = @($wanted | Where-Object { -not $after.ContainsKey($_) -or -not $after[$_].StartsWith($system, [StringComparison]::OrdinalIgnoreCase) })
    $told = "$($wanted.Count) of them$(if ($wrong.Count) { "; not from there: $($wrong -join ', ')" })"
    Add-Result 'and the libraries its features need were loaded meanwhile, from System32' ($wanted.Count -ge 8 -and $wrong.Count -eq 0) $told

    # The command line tool, with commands that each need a library of their own - and what shows that
    # the command got that far. (The one that reads a recording from boot does so only with administrator
    # rights, or in a sandbox: it is the test tool's.)
    $sleeper = Start-Owned $victim @('tree', '--depth', '1', '--life', '60', '--tag', "sec$PID") -Window Hidden
    $damaged = Join-Path $box.Root 'BootTrace\TaskWardenBoot.etl'   # (reading it needs the library for traces)
    $null = New-Item -ItemType Directory -Force (Split-Path -Parent $damaged)
    [IO.File]::WriteAllBytes($damaged, (New-Object byte[] 65536))
    $dump = Join-Path $box.Root 'victim.dmp'
    $held = [IO.File]::Open((Join-Path $box.Root 'held.txt'), [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite, [IO.FileShare]::Read)
    $idle = @()
    try {
        $commands = @(
            @{ words = @('version'); works = { param($r) $r.Text -match '^tw \d' } }
            @{ words = @('sys'); works = { param($r) $r.Code -eq 0 -and $r.Text } }
            @{ words = @('services'); works = { param($r) $r.Code -eq 0 -and $r.Text } }
            @{ words = @('startup'); works = { param($r) $r.Code -eq 0 } }
            @{ words = @('ports'); works = { param($r) $r.Code -eq 0 -and $r.Text } }
            @{ words = @('taskbar'); works = { param($r) $r.Text } }
            @{ words = @('info', "$PID"); works = { param($r) $r.Text -match 'powershell' } }
            @{ words = @('modules', "$($sleeper.Id)"); works = { param($r) $r.Text -match 'victim\.exe' } }
            @{ words = @('locks', $held.Name); works = { param($r) $r.Text -match "\b$PID\b" } }
            @{ words = @('dump', "$($sleeper.Id)", $dump); works = { param($r) (Test-Path -LiteralPath $dump) -and (Get-Item -LiteralPath $dump).Length -gt 0 } }
            @{ words = @('history', 'boot', 'import'); works = { param($r) $r.Text -or $r.Errors }; boxed = $true }
        )
        foreach ($command in $commands) {
            $where = @{ Program = Join-Path $stage $ShippedToolFile }
            if ($command.ContainsKey('boxed')) { $where = @{ Program = Join-Path $stage $ToolFile; Sandbox = $box } }
            $result = Invoke-Tw $command.words @where -Environment $environment -Folder $stage
            if (-not (& $command.works $result)) { $idle += "$($command.words -join ' ') (exit $($result.Code)) $($result.Errors.Trim())" }
        }
    } finally { $held.Dispose() }
    Add-Result 'the command line tool runs from that folder: every command does what it is asked' ($idle.Count -eq 0) ($idle -join '; ')

    $told = @(Get-ChildItem -LiteralPath $marks | ForEach-Object { $_.Name })
    Add-Result "none of the $($names.Count) planted DLLs was loaded - from the program's folder, the current folder or the PATH" ($told.Count -eq 0) ($told -join ', ')
    # That a planted DLL tells at all: loaded on purpose, by a program that is asked to, it leaves its mark.
    $load = "Add-Type -Namespace Sec -Name Loader -MemberDefinition '[DllImport(`"kernel32.dll`", CharSet = CharSet.Unicode)] " +
            "public static extern System.IntPtr LoadLibraryW(string path);'; [Sec.Loader]::LoadLibraryW('$((Join-Path $stage 'version.dll').Replace("'", "''"))')"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($load))
    $loader = Invoke-Program -Program (Get-WindowsPowerShell) -Arguments @('-NoProfile', '-NonInteractive', '-EncodedCommand', $encoded) -Environment @{ TW_PLANTED_MARK = $marks }
    $told = @(Get-ChildItem -LiteralPath $marks | ForEach-Object { $_.Name })
    $marked = @($told | Where-Object { $_ -match '^loaded-version\.dll-into-powershell' }).Count -eq 1
    Add-Result 'a planted DLL does leave its mark when something loads it' $marked "exit $($loader.Code); $($told -join ', ')"
}

# ---------------------------------------------------------------- standing in for Task Manager
$tests['standin'] = {
    # The registration, by the test program in its sandbox.
    $box = New-Sandbox
    $installed = Join-Path $box.Root "Program Files\Task Warden\$AppFile"
    $ended = Invoke-App $box @('--taskmgr-only', '--machine-only', '--taskmgr', 'on')
    $refused = $ended -ne 0 -and $ended -ne -1 -and (Get-StandIn $box) -eq ''
    Add-Result 'a copy that is not installed refuses to become the stand-in (Windows would start it with administrator rights)' $refused "exit $ended, '$(Get-StandIn $box)'"
    $ended = Invoke-App $box @('--install', '--taskmgr', 'on')
    Add-Result 'installed, the stand-in is the installed copy and no other' ($ended -eq 0 -and (Get-StandIn $box).StartsWith("`"$installed`" ")) (Get-StandIn $box)
    # Started the way Windows starts a stand-in: first the marker from the registration, then whatever
    # the program that asked for Task Manager put on its command line. Nothing after the marker may be
    # acted on.
    $marker = (Get-StandIn $box) -replace '^"[^"]*" ', ''
    Add-Result 'the registration puts a marker first that the caller of Task Manager cannot supply or remove' ($marker -match '^--[a-z-]+$') $marker
    $ended = Complete-App (Start-Owned $testApp @($marker, 'x') -Window Hidden -Environment (Get-PrivateProfile)) 15
    Add-Result 'the test program does not stand in for Task Manager, whatever is registered' ($ended -eq 2) "exit $ended"

    # What comes up when Windows does start it: the program that is handed out.
    $check = 'started as the stand-in it comes up as a task manager and ignores the rest of the command line'
    if (Test-UserCopyRuns) {
        Add-Skip $check 'a copy of Task Warden is running in this session: started like this, a second one would call that one to the front and end'
        return
    }
    # (Each of the switches would show if it were obeyed after all - a copy that ends at once, with a report
    # that nothing was changed, or because it knows no such switch; a console instead of a window; a sandbox
    # that somebody made - and none of them would do any harm.)
    $trap = Join-Path $box.Root 'trap'
    $rest = @('x', '--taskmgr-only', '--machine-only', '--taskmgr', 'keep', '--rescue-console', '--no-such-switch', '--sandbox', $trap)
    $copy = Start-ShippedApp (@($marker) + $rest)
    $window = Wait-MainWindow $copy
    Start-Sleep -Seconds 3
    $itself = -not $copy.HasExited -and $Win::TitleOf($window) -like 'Task Warden*'
    Add-Result $check ($itself -and -not (Test-Path -LiteralPath $trap)) "window '$($Win::TitleOf($window))'"
    Add-Result 'and closes when asked, with exit code 0' ((Close-Owned $copy) -and $copy.ExitCode -eq 0) (Format-Ending $copy.ExitCode)
}

# ---------------------------------------------------------------- reporting from the elevated half: only through a pipe whose name the program made itself
# This is how a copy without rights hears from the one with rights that it had Windows start. The program
# that is handed out is asked to leave Ctrl+Shift+Esc as it is, which changes nothing and needs no rights,
# and to report that through this pipe.
$reportThrough = @('--taskmgr-only', '--machine-only', '--taskmgr', 'keep', '--report-pipe')
# What became of a run that was to report through a pipe, for a message.
function Format-Ending([int]$Code) { if ($Code -eq -1) { 'the program was not done after a minute and was ended: it hung' } else { "exit $Code" } }
# Does the program connect to a pipe of this name? @{ Connected; Said; Exit }. A run that hangs has
# Exit -1, whether it had connected before that or not: that is no refusal.
function Test-PipeName([string]$Name) {
    # (With room for the report: this side reads only once the program has ended, and a pipe without a
    # buffer would keep the program waiting in its write until then.)
    $pipe = @($Name, [IO.Pipes.PipeDirection]::In, 1, [IO.Pipes.PipeTransmissionMode]::Byte, [IO.Pipes.PipeOptions]::Asynchronous, 65536, 0)
    $server = New-Object System.IO.Pipes.NamedPipeServerStream -ArgumentList $pipe
    try {
        $waiting = $server.BeginWaitForConnection($null, $null)
        $ended = Invoke-ShippedApp ($reportThrough + $Name)
        $connected = $waiting.AsyncWaitHandle.WaitOne(500)
        $said = ''
        if ($connected) {
            $server.EndWaitForConnection($waiting)
            $reader = New-Object System.IO.StreamReader $server, ([Text.Encoding]::UTF8)
            $said = ($reader.ReadToEnd() -replace '[^\x20-\x7E]+', ' ').Trim()   # (the text is framed by a few binary numbers)
        }
        return @{ Connected = $connected; Said = $said; Exit = $ended }
    } finally { $server.Dispose() }
}
$tests['pipe'] = {
    $digits = '0123456789abcdef0123456789abcdef'
    $good = Test-PipeName "TaskWarden-report-$digits"
    $told = "$(Format-Ending $good.Exit); $(if ($good.Connected) { "it connected and said: $($good.Said)" } else { 'it never connected' })"
    Add-Result 'the report goes through a pipe with a name of the kind the program makes' ($good.Connected -and $good.Said -and $good.Exit -eq 0) $told
    # Pipes that are there and would take the report, under names it never makes: too short, another
    # stem, too long, a digit that is none, capitals.
    $names = 'TaskWarden-report-zzzz', "OtherProgram-report--$digits", "TaskWarden-report-${digits}0", "TaskWarden-report-$($digits.Substring(1))g",
             "TaskWarden-report-$($digits.ToUpperInvariant())"
    foreach ($name in $names) {
        $bad = Test-PipeName $name
        $told = "$(Format-Ending $bad.Exit)$(if ($bad.Connected) { "; it opened the pipe and said: $($bad.Said)" })"
        Add-Result "a pipe called '$name' is not opened; the work is still done" (-not $bad.Connected -and $bad.Exit -eq 0) $told
    }
    # A name that leaves the pipes and leads to a file: one of this test's own, whatever becomes of it.
    $file = Join-Path (New-TestFolder 'report') 'report-target.txt'
    Set-Content -LiteralPath $file -Value 'do not touch' -Encoding ascii
    $ended = Invoke-ShippedApp ($reportThrough + "..\$file")
    $untouched = (Get-Content -LiteralPath $file -Raw).Trim() -eq 'do not touch'
    Add-Result 'a name that leads out of the pipes to a file does not write there' ($untouched -and $ended -ne -1) (Format-Ending $ended)
}

# ---------------------------------------------------------------- a history file that is a second name for another file
$tests['links'] = {   # writing to it would write to that file
    $steps = 'wait:2500;options:;wait:120000'
    # First without a link: that the copy writes a history file at all in the time it gets, and what it is called.
    $plain = New-Sandbox
    $run = Start-Scripted $plain $steps 'links1'
    $files = { Get-ChildItem -LiteralPath $plain.History -Filter 'processes-*.tsv' -ErrorAction SilentlyContinue | Where-Object { $_.Length -gt 0 } }
    if (-not (Wait-Until { @(& $files).Count -gt 0 } 40)) { throw 'the copy wrote no history file within 40 seconds' }
    $needed = [math]::Ceiling(((Get-Date) - $run.Copy.StartTime).TotalSeconds)
    $fileName = @(& $files)[0].Name
    $null = Close-Owned $run.Copy

    $box = New-Sandbox
    $null = New-Item -ItemType Directory -Force $box.History
    $precious = Join-Path $box.Root 'precious.txt'
    Set-Content -LiteralPath $precious -Value 'do not touch' -Encoding ascii
    [TaskWardenTools.HardLinks]::Create((Join-Path $box.History $fileName), $precious)
    if ([TaskWardenTools.HardLinks]::Count($precious) -ne 2) { throw 'the second name for the file was not made' }
    $run = Start-Scripted $box $steps 'links2'
    $options = @(Wait-LogLines $run.Log '^options:' 1)[0]
    Start-Sleep -Seconds ($needed + 5)
    $alive = -not $run.Copy.HasExited
    $null = Close-Owned $run.Copy   # (it writes what it still has when it is closed: one more chance to get it wrong)
    Add-Result 'test setup: the copy was running and meant to write its history' ($alive -and $options -match 'historyOnDisk=1') $options
    $untouched = (Get-Content -LiteralPath $precious -Raw).Trim() -eq 'do not touch'
    $told = "$((Get-Item -LiteralPath $precious).Length) bytes, $([TaskWardenTools.HardLinks]::Count($precious)) names; without the link it wrote within $needed s"
    Add-Result 'a history file that is really another file under a second name is not written to' $untouched $told
}

# ---------------------------------------------------------------- a spreadsheet takes a cell that begins with = for a formula and carries it out
$tests['exports'] = {
    $box = New-Sandbox
    $formula = Join-Path $box.Root '=1+1.exe'   # a program with such a name, which anybody can start
    Copy-Item -LiteralPath $victim -Destination $formula
    $run = Start-Scripted $box 'wait:2500;options:;wait:120000' 'exports'
    $null = @(Wait-LogLines $run.Log '^options:' 1)
    $process = Start-Owned $formula @('tree', '--depth', '1', '--life', '30') -Window Hidden
    Start-Sleep -Seconds 4
    $live = Invoke-Tw @('ps', '--csv', '-f', '1+1.exe') -Sandbox $box
    Stop-Owned $process
    Start-Sleep -Seconds 4
    if (-not (Close-Owned $run.Copy)) { throw 'the copy that records did not close when asked' }
    $file = Join-Path $box.Root 'export.csv'
    $export = Invoke-Tw @('history', 'export', $file, '1+1.exe') -Sandbox $box
    $table = Invoke-Tw @('history', '1+1.exe', '--csv') -Sandbox $box
    $cases = @(
        @{ what = 'tw ps --csv'; lines = $live.Lines; errors = $live.Errors }
        @{ what = 'tw history --csv'; lines = $table.Lines; errors = $table.Errors }
        @{ what = 'tw history export'; lines = @(Get-LogLines $file); errors = $export.Errors }
    )
    foreach ($case in $cases) {
        $rows = @($case.lines | Where-Object { $_ -match '1\+1\.exe' })
        $bare = @($rows | Where-Object { $_ -match '(^|,)"?=' })
        $told = if ($rows.Count) { "$($rows.Count) rows, $($bare.Count) of them with a cell that begins with =" } else { "the program is not in it. $($case.errors)" }
        Add-Result "$($case.what): a name that begins like a formula is written as plain text" ($rows.Count -gt 0 -and $bare.Count -eq 0) $told
    }
    $none = Invoke-Tw @('history', '--json', '--dir', (Join-Path $box.Root 'no-history')) -Sandbox $box
    $clear = if ($none.Code -eq 0) { ($none.Text -replace '\s', '') -eq '[]' } else { $none.Errors -match 'no-history' }
    Add-Result 'a history folder that does not exist gives an empty list, or is named in a message' $clear "exit $($none.Code) $($none.Errors.Trim())"
}

# ---------------------------------------------------------------- with administrator rights
# Every command here is one that would change nothing if it were carried out after all.
$elevatedTests = @{}
$elevatedTests['elevated'] = {
    $unwanted = Join-Path $script:Suite.OutDir "security-unwanted-$PID"   # a folder nobody makes, unless the switch is obeyed
    foreach ($program in $tool, $testTool) {
        $said = Invoke-Program -Program $program -Arguments @('history', 'boot', 'status', '--sandbox', $unwanted)
        $refused = $said.Code -eq 2 -and $said.Errors -match 'sandbox' -and -not $said.Text.Trim() -and -not (Test-Path -LiteralPath $unwanted)
        $name = Split-Path -Leaf $program
        Add-Result "elevated, $name refuses a command that names a sandbox, rather than run it for real" $refused "exit $($said.Code): $($said.Errors.Trim())"
    }
    # An elevated copy takes its settings folder from the machine's list of profiles, not from an
    # environment variable handed to it. (What it prints is the real history: only whether the folder
    # is named in it is told.)
    $fake = Join-Path $script:Suite.Profile 'fake-appdata'
    $said = Invoke-Program -Program $tool -Arguments @('history', '-n', '1') -Environment @{ APPDATA = $fake; LOCALAPPDATA = $fake; USERPROFILE = $fake }
    $own = $said.Code -eq 0 -and -not (Test-Path -LiteralPath $fake) -and "$($said.Text)$($said.Errors)" -notmatch 'fake-appdata'
    Add-Result 'an elevated copy does not let the environment choose its settings folder' $own "exit $($said.Code)"
    $said = Get-Entry @((Invoke-Tw @('version')).Lines | Where-Object { $_ -match '^\s*protections\b' }) 0
    Add-Result 'every protection an elevated copy asks Windows for is in force' ($said -match '\ball ([1-9]\d*) in force') "$said".Trim()
    # The program that is handed out knows no such switches, whatever rights it has. The test program knows
    # them, and takes none of them from anybody when it has these rights.
    $log = Join-Path $script:Suite.Profile 'elevated-install.log'
    $cases = @(
        @{ what = 'a log file named on its command line'; switches = @('--install-log', $log) }
        @{ what = 'a sandbox named on its command line'; switches = @('--sandbox', $unwanted) }
    )
    foreach ($program in $app, $testApp) {
        foreach ($case in $cases) {
            $ended = Complete-App (Start-Owned $program (@('--taskmgr-only', '--machine-only', '--taskmgr', 'keep') + $case.switches) -Window Hidden) 30
            if ($ended -eq -1) { throw "an elevated copy of $(Split-Path -Leaf $program) with a test switch did not end by itself" }
            $nothing = -not (Test-Path -LiteralPath $log) -and -not (Test-Path -LiteralPath $unwanted)
            $check = "elevated, $(Split-Path -Leaf $program) refuses $($case.what): nothing is done and nothing written"
            Add-Result $check ($ended -eq 2 -and $nothing) "exit $ended"
        }
    }
}

# ---------------------------------------------------------------- with administrator rights: links that an ordinary program made
# An elevated copy keeps its files in the real profile and takes no sandbox, so a link cannot be put
# in the place of its settings folder without touching real files. But that it follows no such link is
# a property of the process, wherever the link lies (hardenForRights in src\core\hardening.cpp). So it
# is tried on "tw history --dir", which only reads, in a scratch folder of its own:
#   $LinkFolder\target           a folder
#   $LinkFolder\link             a junction to it, made without administrator rights
#   $LinkFolder\target\history   made here: a history folder as an elevated copy trusts it, one record in it
#   $LinkFolder\own              made here: a second junction to target
# The first two are made by elevated-tests.ps1 before it asks for the rights, which also removes them.
$elevatedTests['junctions'] = {
    $check = 'a link that was made without administrator rights is not followed by a copy that has them'
    if (-not $LinkFolder) {
        Add-Skip $check 'the link has to be made before there are administrator rights: start tools\tests\elevated-tests.ps1 from an ordinary prompt'
        return
    }
    $target = Join-Path $LinkFolder 'target'; $link = Join-Path $LinkFolder 'link'; $own = Join-Path $LinkFolder 'own'
    foreach ($place in $LinkFolder, $target, $link) { if (-not (Test-Path -LiteralPath $place -PathType Container)) { throw "$place is not there" } }
    $isLink = { param($path) ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint) -ne 0 }
    if ((& $isLink $LinkFolder) -or (& $isLink $target) -or -not (& $isLink $link)) { throw 'the folders are not the ones elevated-tests.ps1 makes' }

    $said = Get-Entry @((Invoke-Tw @('version')).Lines | Where-Object { $_ -match '^\s*protections\b' }) 0
    if ($said -match 'did not accept:.*junctions') { Add-Skip $check 'this version of Windows does not have that protection for programs (Windows 11 has it)'; return }

    $marker = "tw-link-marker-$PID.exe"
    $history = Join-Path $target 'history'
    $file = Join-Path $history "processes-$([DateTime]::UtcNow.ToString('yyyyMMdd', [Globalization.CultureInfo]::InvariantCulture)).tsv"
    # What a command says that is asked for the history in a folder: the record, or not, and why.
    $look = {
        param($folder)
        $answer = Invoke-Tw @('history', '--dir', $folder, '--json')
        return @{ Shown = $answer.Text -match [regex]::Escape($marker); Told = "exit $($answer.Code): $($answer.Errors.Trim())"; Code = $answer.Code }
    }
    try {
        # Owned by the administrators, and closed to everybody else: an elevated copy reads no other.
        $closed = New-Object System.Security.AccessControl.DirectorySecurity
        $closed.SetSecurityDescriptorSddlForm('O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)')
        $null = [IO.Directory]::CreateDirectory($history, $closed)
        $record = [TaskWardenTools.HistoryFile]::OfOneProcess($marker, 4321, [DateTime]::UtcNow.AddHours(-1))
        [IO.File]::WriteAllText($file, $record, (New-Object System.Text.UTF8Encoding $false))
        $null = New-Item -ItemType Junction -Path $own -Value $target
        foreach ($place in $link, $own) { if (-not (Test-Path -LiteralPath (Join-Path $place 'history'))) { throw "$place does not lead to the folder it is to lead to" } }

        $straight = & $look $history
        Add-Result 'test setup: asked for the folder itself, an elevated copy reads the record in it' $straight.Shown $straight.Told
        $through = & $look (Join-Path $link 'history')
        Add-Result $check (-not $through.Shown -and $through.Code -ne 0) $through.Told
        $mine = & $look (Join-Path $own 'history')
        Add-Result 'while the same link made by an administrator is: it is who made it that decides' $mine.Shown $mine.Told
    } finally {
        # One by one, and nothing recursively: a link is removed, never what it leads to.
        if (Test-Path -LiteralPath $own) { [IO.Directory]::Delete($own, $false) }
        if (Test-Path -LiteralPath $file) { [IO.File]::Delete($file) }
        if (Test-Path -LiteralPath $history) { [IO.Directory]::Delete($history, $false) }
    }
}

$titles = @{
    built = 'what the programs are built with'; planted = 'DLLs planted beside the program, in the current folder and on the PATH'
    standin = 'standing in for Task Manager'; pipe = 'reporting from the elevated half'; links = 'files in the settings folder'
    exports = 'exports a spreadsheet will open'; elevated = 'with administrator rights'
    junctions = 'with administrator rights: links that an ordinary program made'
}

$code = 1
try {
    if ($LinkFolder -and -not $Elevated) { throw '-LinkFolder goes with -Elevated' }
    $groups = if ($Elevated) { @('elevated', 'junctions') } else { @('built', 'planted', 'standin', 'pipe', 'links', 'exports') }
    if ($Elevated) { $tests = $elevatedTests }
    $chosen = @(Select-Groups $Only $groups $groups)
    Open-Suite -Name 'security' -OutDir $OutDir -Keep:$Keep
    $app = Get-BuiltProgram $ShippedAppFile
    $tool = Get-BuiltProgram $ShippedToolFile
    $testApp = Get-BuiltProgram $AppFile
    $testTool = Get-BuiltProgram $ToolFile
    if (-not $Elevated) {
        $planted = Build-Helper 'planted'
        $victim = Build-Helper 'victim'
    }
    foreach ($group in $groups) { if ($chosen -contains $group) { Invoke-Section $titles[$group] $tests[$group] } }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
