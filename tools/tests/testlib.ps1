# What the scripts under tools\ share: the test suites beside this file, and those in tools\dev and
# tools\gen. Dot-source it, from here or from one of the other two:
#   . (Join-Path $PSScriptRoot 'testlib.ps1')
#   . (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
#
# The rules it carries for all of them:
#   - Where the repository, the build folder and the other scripts are is worked out here, once
#     ($RepositoryRoot, $ToolsFolder). No other script counts folders.
#   - Every program a script starts belongs to a job object of that script (ProcessJob in
#     testlib.cs). It is ended through that, with everything it started, when its section is over,
#     and by Windows itself should the script be interrupted. Nothing is ever ended by a number
#     noted earlier, or by name.
#   - The suites drive taskwarden-test.exe and tw-test.exe, which have what a test needs in them: a
#     sandbox, a script for the window, failures made on purpose. The programs that are handed out have
#     nothing of it, and are started for what only their own files can answer (Start-ShippedApp).
#   - Test copies of Task Warden never see the real settings: each gets a profile folder of its own
#     through its environment, and --sandbox or --instance-name on top.
#   - A check passes, fails or is skipped with a reason; the three are counted apart. A section that
#     cannot go on counts as a failure, and so does a run in which nothing was checked.
#   - A copy that is driven by a script, drawn off screen or timed says at its end what went wrong in
#     it unnoticed, and that is looked at after every section (Add-RunResults): no suite has to ask.
#     So are the steps of the scripts: one that did not find what it names is a failed check that names it.
#   - What a script calls the controls of the window stands in one table (Get-ControlStep).
#   - Exit codes, the same for every suite: 0 nothing failed; 1 something did (or the suite could
#     not run); with -FailOnSkip, 1 also when something was skipped.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$script:ToolsFolder = Split-Path -Parent $PSScriptRoot
$script:RepositoryRoot = Split-Path -Parent $script:ToolsFolder
. (Join-Path $script:ToolsFolder 'dev\msvc-env.ps1')   # (brings run-program.ps1)
Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'testlib.cs'))) -IgnoreWarnings
Add-Type -AssemblyName System.Drawing

$script:Win = [TaskWardenTools.Win]             # the calls about windows, for short: $Win::MainWindow($id)
$script:Desktops = [TaskWardenTools.Desktops]
$script:NoWindow = [IntPtr]::Zero
$script:TestKeyRoot = 'HKCU:\Software\TaskWardenTest'   # where a sandboxed copy keeps what would be registry settings
$script:AppWindowClass = 'TaskWardenWindow'     # of the program's own window (kClassName in src\ui\widget_window.cpp)
$script:AppFile = 'taskwarden-test.exe'         # the programs the suites drive (src\hooks\program_names.h) ...
$script:ToolFile = 'tw-test.exe'
$script:ShippedAppFile = 'taskwarden.exe'       # ... and those that are handed out
$script:ShippedToolFile = 'tw.exe'
$script:Suite = $null

# ================================================================ with and without administrator rights
# Test copies of the program run in a sandbox (--sandbox, --instance-name). A copy that runs with
# administrator rights takes no such switches, on purpose, and ends without doing anything: under an
# elevated prompt a suite would test nothing. So the scripts that start test copies refuse to run there.
# (The parts that need administrator rights are separate, change nothing, and are started with
# -Elevated or with tools\tests\elevated-tests.ps1.)
$script:IsAdministrator = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

# Each is an error, which ends the script that asks unless it chooses to handle it.
function Assert-NotElevated([string]$ScriptName) {
    if ($script:IsAdministrator) {
        throw "$ScriptName must be run from an ordinary (not elevated) prompt: a copy of Task Warden with administrator rights " +
              'does not take the switches that keep a test copy apart from the real one.'
    }
}
function Assert-Elevated([string]$ScriptName) {
    if (-not $script:IsAdministrator) { throw "$ScriptName needs a PowerShell started as administrator (tools\tests\elevated-tests.ps1 asks for one)." }
}

# ================================================================ a suite and its results
# Call once, before anything else, and Close-Suite in a finally block.
function Open-Suite {
    param([Parameter(Mandatory = $true)][string]$Name, [string]$OutDir = '', [switch]$Keep)
    if (-not $OutDir) { $OutDir = Join-Path $script:RepositoryRoot 'build\tests\out' }
    $OutDir = Resolve-NewPath $OutDir
    $null = New-Item -ItemType Directory -Force $OutDir
    $script:Suite = @{
        Name = $Name; OutDir = $OutDir; Keep = [bool]$Keep; Passed = 0; Failed = 0; Skipped = 0; Boxes = 0
        Folders = New-Object System.Collections.ArrayList   # removed at the end
        KeyNames = New-Object System.Collections.ArrayList  # registry keys of this run's sandboxes: removed at the end
        Watched = New-Object System.Collections.ArrayList   # copies whose own report has not been read yet (see Add-RunResults)
        Reports = New-Object System.Collections.ArrayList   # what the others reported, not judged yet
        Judged = New-Object System.Collections.ArrayList    # logs whose steps a test has looked at itself (see Add-StepResult)
        Runs = 0
        Profile = ''
    }
    $script:Suite.Profile = New-TestFolder 'profile'
    # The settings file of copies that have no sandbox of their own: built-in defaults, and nothing of
    # theirs among the user's own icons in the notification area or on the taskbar.
    $settings = Join-Path $script:Suite.Profile 'Roaming\Task Warden'
    $null = New-Item -ItemType Directory -Force $settings, (Join-Path $script:Suite.Profile 'Local')
    Set-Content -LiteralPath (Join-Path $settings 'settings.ini') -Encoding ascii -Value 'trayIcon=0', 'readout.show=0'
    $Win::UsePhysicalPixels()
}

# Ends what is still running and removes what this run made. Runs in finally blocks, also after
# Ctrl+C, when nothing may be written to the pipeline any more: it neither writes there nor throws.
function Close-Suite {
    Close-ProcessJob
    if (-not $script:Suite -or $script:Suite.Keep) { return }
    foreach ($folder in @($script:Suite.Folders)) {
        Remove-Folder $folder
        if (Test-Path -LiteralPath $folder) { [Console]::Error.WriteLine("This could not be removed (a program may still have it open): $folder") }
    }
    foreach ($name in @($script:Suite.KeyNames)) {
        foreach ($key in @(Find-SandboxKeys $name)) { Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue }
    }
    # The key they all lie under goes with the last of them. (This call refuses a key that has others
    # under it, without a question: a suite running at the same time keeps its own.)
    try { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey('Software\TaskWardenTest', $false) } catch { }
}

function Remove-Folder([string]$Path) {
    foreach ($attempt in 1..10) {   # (a program that has just ended can keep its files for a moment)
        if (-not (Test-Path -LiteralPath $Path)) { return }
        try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop } catch { Start-Sleep -Milliseconds 300 }
    }
}

function Add-Result([string]$Check, $Ok, [string]$Detail = '') {
    if ([bool]$Ok) { $script:Suite.Passed++; $verdict = 'PASS' } else { $script:Suite.Failed++; $verdict = 'FAIL' }
    if ($Detail) { "$verdict  $Check  ($Detail)" } else { "$verdict  $Check" }
}
# A check that could not be made here and now. Not a pass: it is counted apart and named in the summary.
function Add-Skip([string]$Check, [string]$Reason) {
    $script:Suite.Skipped++
    "SKIP  $Check  ($Reason)"
}
function Add-Note([string]$Text) { "      $Text" }

function Write-Summary {
    $passed = $script:Suite.Passed; $failed = $script:Suite.Failed; $skipped = $script:Suite.Skipped
    ''
    "$($script:Suite.Name): $($passed + $failed + $skipped) checks, $passed passed, $failed failed, $skipped skipped"
    if ($passed + $failed -eq 0) { 'Nothing was checked, so this is not a pass.' }
}
function Get-ExitCode([switch]$FailOnSkip) {
    if ($script:Suite.Failed -or $script:Suite.Passed -eq 0) { return 1 }
    if ($FailOnSkip -and $script:Suite.Skipped) { return 1 }
    return 0
}

# What went wrong, and in which line of which script.
function Format-Failure($Problem) {
    $at = $Problem.InvocationInfo
    $place = if ($at -and $at.ScriptName) { " [$([IO.Path]::GetFileName($at.ScriptName)):$($at.ScriptLineNumber)]" } else { '' }
    return "$($Problem.Exception.Message)$place"
}

# One group of checks, on its own: what it starts is ended when it is over, and a problem in it
# (a set-up step that failed, an error in the script) is one failure and does not touch the others.
# Copies it has driven are asked to close, and what they report about themselves is checked as well.
# $Cleanup runs before its programs are ended. The variables a section sets are its own.
#
# A copy that has opened its rescue screen shows it on a desktop of its own. When such a copy is ended with
# its section, nothing of the program is left to bring the user back, and Windows leaves the display on that
# desktop, with nothing on it. So the section does it, and counts it as a failure: no check ends that way.
function Invoke-Section {
    param([Parameter(Mandatory = $true)][string]$SectionTitle, [Parameter(Mandatory = $true)][scriptblock]$SectionBody, [scriptblock]$Cleanup = $null)
    ''
    "--- $SectionTitle ---"
    Open-ProcessJob
    $shownBefore = [TaskWardenTools.Desktops]::Shown()   # the desktop the user is looking at
    try {
        try { & $SectionBody }
        catch { Add-Result "'$SectionTitle' could be carried out to its end" $false (Format-Failure $_) }
        try { Add-RunResults }
        catch { Add-Result 'what the copies reported about themselves could be read' $false (Format-Failure $_) }
    } finally {
        if ($Cleanup) { try { $null = & $Cleanup } catch { } }
        Close-ProcessJob
        $shownNow = [TaskWardenTools.Desktops]::Shown()
        if ($shownBefore -and $shownNow -like 'TaskWardenRescue*' -and $shownNow -ne $shownBefore) {
            $back = [TaskWardenTools.Desktops]::SwitchTo($shownBefore)
            Add-Result 'the display is on the user''s own desktop when the section is over' $false "it was on '$shownNow', the rescue screen of a copy that had been ended; put back on '$shownBefore': $back"
        }
    }
}

# Which groups to run: what was asked for with -Only, checked against what there is (an unknown name
# is an error, not a run without checks), or the default. Accepts 'a,b' as one text, which is how a
# list arrives through powershell -File.
function Select-Groups([string[]]$Only, [string[]]$Known, [string[]]$Default) {
    $asked = @(@($Only) | ForEach-Object { "$_" -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if (-not $asked.Count) { return $Default }
    foreach ($name in $asked) { if ($Known -notcontains $name) { throw "-Only: there is no group '$name'. There are: $($Known -join ', ')." } }
    return $asked
}

# ================================================================ programs
function Open-ProcessJob { $script:ProcessJob = New-Object TaskWardenTools.ProcessJob -ArgumentList $true, ([uint64]0) }
function Close-ProcessJob {   # runs in finally blocks: see Close-Suite
    $job = $script:ProcessJob
    $script:ProcessJob = $null
    if (-not $job) { return }
    try { $null = $job.EndAll(10000) } catch { }
    $job.Dispose()
}

function Get-BuiltProgram([string]$FileName) {
    $path = Join-Path $script:RepositoryRoot "build\release\$FileName"
    if (-not (Test-Path -LiteralPath $path)) { throw "$path not found: build first (.\build.ps1)." }
    return $path
}

# Starts a program as a member of the job that is open and returns its Process object, which holds a
# handle: HasExited, ExitCode and WaitForExit speak about this very process, whatever becomes of its
# number.
function Start-Owned {
    param(
        [Parameter(Mandatory = $true)][string]$Program,
        [string[]]$Arguments = @(),
        [ValidateSet('Normal', 'Hidden', 'Minimized')][string]$Window = 'Normal',
        [hashtable]$Environment = @{},   # what differs from this script's own
        [string]$Folder = '',            # its current folder
        [string]$OutputFile = '',        # receives what a console program prints
        $LimitedJob = $null              # a second job it becomes a member of
    )
    if (-not $script:ProcessJob) { throw 'Start-Owned: there is no open job to start it in.' }
    $show = @{ Hidden = 0; Normal = 1; Minimized = 7 }[$Window]
    $commandLine = Join-Arguments (@($Program) + $Arguments)
    return $script:ProcessJob.Start($Program, $commandLine, $Folder, $show, $Environment, $OutputFile, $LimitedJob)
}

# The variables that give a test copy a profile of its own.
function Get-PrivateProfile([hashtable]$More = @{}) {
    $variables = @{ APPDATA = (Join-Path $script:Suite.Profile 'Roaming'); LOCALAPPDATA = (Join-Path $script:Suite.Profile 'Local') }
    foreach ($name in @($More.Keys)) { $variables[$name] = $More[$name] }
    return $variables
}

# Starts a test copy of the window program (the test program just built, unless $Program names another).
# One that is driven by a script, drawn off screen or timed is watched: see Add-RunResults.
function Start-App {
    param(
        [string[]]$Arguments = @(),
        $Sandbox = $null,
        [string]$Program = '',
        [ValidateSet('Normal', 'Hidden', 'Minimized')][string]$Window = 'Normal',
        [hashtable]$Environment = @{},
        [string]$Folder = '',
        $LimitedJob = $null
    )
    if (-not $Program) { $Program = Get-BuiltProgram $script:AppFile }
    $name = @('--log', '--screenshot', '--timing' | ForEach-Object { Get-ArgumentOf $Arguments $_ } | Where-Object { $_ }) | Select-Object -First 1
    $scripted = $Arguments -contains '--do'
    $steps = ''
    $report = Get-ArgumentOf $Arguments '--timing'
    if (-not $report -and ($scripted -or $Arguments -contains '--screenshot')) {
        $script:Suite.Runs++
        $report = Join-Path $script:Suite.Profile "report$($script:Suite.Runs).txt"
        $Arguments = $Arguments + @('--timing', $report)
    }
    if ($scripted) {
        $steps = Get-ArgumentOf $Arguments '--log'   # (what became of each step)
        if (-not $steps) {
            $steps = [IO.Path]::ChangeExtension($report, '.log')
            $Arguments = $Arguments + @('--log', $steps)
        }
    }
    if ($Sandbox) { $Arguments = @('--sandbox', $Sandbox.Root) + $Arguments }
    $copy = Start-Owned -Program $Program -Arguments $Arguments -Window $Window -Environment (Get-PrivateProfile $Environment) -Folder $Folder -LimitedJob $LimitedJob
    if ($report) { Watch-Copy $copy $report $(if ($name) { [IO.Path]::GetFileNameWithoutExtension($name) } else { 'a scripted copy' }) $steps }
    return $copy
}
# Starts the program that is handed out, or a copy of its file, with exactly these arguments. It has no
# sandbox: its settings and its history are in this run's own profile, and everything else it looks at is
# what the user's copy looks at. So no arguments are given to it that would change something if they were
# carried out; and it gets --new-instance or does not run beside a copy of the user's (see Test-UserCopyRuns),
# which it would otherwise call to the front instead of showing a window of its own.
function Start-ShippedApp {
    param(
        [string[]]$Arguments = @(),
        [string]$Program = '',
        [ValidateSet('Normal', 'Hidden', 'Minimized')][string]$Window = 'Normal',
        [hashtable]$Environment = @{},
        [string]$Folder = ''
    )
    if (-not $Program) { $Program = Get-BuiltProgram $script:ShippedAppFile }
    return Start-Owned -Program $Program -Arguments $Arguments -Window $Window -Environment (Get-PrivateProfile $Environment) -Folder $Folder
}
# Does a copy that somebody works with run in this session? It is there under one of the names that copies
# find each other by (pipeName and kNames in src\app\instance.cpp; test copies have others).
function Test-UserCopyRuns {
    $session = [Diagnostics.Process]::GetCurrentProcess().SessionId
    foreach ($number in 0..3) { if ([TaskWardenTools.Pipes]::Exists("TaskWarden.$session.$number")) { return $true } }
    return $false
}
# The value that follows a switch in a list of arguments; empty when the switch is not there.
function Get-ArgumentOf([string[]]$Arguments, [string]$Name) {
    $at = [array]::IndexOf($Arguments, $Name)
    if ($at -ge 0 -and $at + 1 -lt $Arguments.Count) { return $Arguments[$at + 1] }
    return ''
}

# Starts a sandboxed copy whose window carries out a script (--do). Returns @{ Copy; Log }: its
# process, and the file it writes the outcome of the steps to. A crash ends it, and starts nothing.
function Start-Scripted {
    param(
        [Parameter(Mandatory = $true)]$Sandbox,
        [Parameter(Mandatory = $true)][string]$Steps,
        [Parameter(Mandatory = $true)][string]$Name,
        [string]$Program = '',
        [string[]]$More = @()
    )
    $log = Join-Path $script:Suite.OutDir "$($script:Suite.Name)-$Name.log"
    Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue
    $copy = Start-App (@('--no-activate', '--no-recover', '--log', $log, '--do', $Steps) + $More) -Sandbox $Sandbox -Program $Program
    return @{ Copy = $copy; Log = $log }
}

# Runs the command line tool to its end: see Invoke-Program for what comes back. In a sandbox that is
# tw-test.exe, the only one that knows of such a thing; without one it is the tw.exe that is handed out.
function Invoke-Tw {
    param([string[]]$Arguments = @(), $Sandbox = $null, [int]$TimeoutSeconds = 60, [string]$Program = '', [hashtable]$Environment = @{}, [string]$Folder = '')
    if (-not $Program) { $Program = Get-BuiltProgram $(if ($Sandbox) { $script:ToolFile } else { $script:ShippedToolFile }) }
    if ($Sandbox) { $Arguments = $Arguments + @('--sandbox', $Sandbox.Root) }
    $variables = Get-PrivateProfile $Environment
    return Invoke-Program -Program $Program -Arguments $Arguments -TimeoutSeconds $TimeoutSeconds -Environment $variables -Folder $Folder
}

# Ends a program this script started. By its handle, so it can be no other; one that has ended is left alone.
function Stop-Owned($Process) {
    if ($null -eq $Process -or $Process.HasExited) { return }
    try { $Process.Kill() } catch { }   # (it ended between the two lines)
    $null = $Process.WaitForExit(5000)
}

# Closes a program's window as its user would and gives it time to go; ends it when it does not.
# True: it went by itself. (A copy of Task Warden is asked through its own window, which it also has
# while it is hidden in the notification area or drawn off screen: what can be seen of it then, the
# readout on the taskbar, does not take this message.)
function Close-Owned($Process, [int]$Seconds = 8) {
    if ($Process.HasExited) { return $true }
    $window = $Win::FindOfClass($Process.Id, $script:AppWindowClass)
    if ($window -eq $NoWindow) { $window = $Win::MainWindow($Process.Id) }
    if ($window -ne $NoWindow) { $null = $Win::PostMessage($window, $Win::WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) }
    if ($Process.WaitForExit($Seconds * 1000)) { return $true }
    Stop-Owned $Process
    return $false
}

# Types keys into the console of a program of ours and returns what its screen shows then. The steps
# are those of console-drive.ps1, which runs in a process of its own for it. The screen is also kept,
# as $Name.txt in the output folder; $WindowFile receives the handle of the console's window.
function Read-Console($Process, [string]$Keys, [string]$Name, [string]$WindowFile = '') {
    $file = Join-Path $script:Suite.OutDir "$Name.txt"
    Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
    $arguments = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $script:ToolsFolder 'dev\console-drive.ps1'))
    $arguments += @('-ProcessId', "$($Process.Id)", '-Out', $file)
    if ($Keys) { $arguments += @('-Keys', $Keys) }
    if ($WindowFile) { $arguments += @('-WindowOut', $WindowFile) }
    $drive = Invoke-Program -Program (Get-WindowsPowerShell) -Arguments $arguments -TimeoutSeconds 40
    $screen = if (Test-Path -LiteralPath $file) { [IO.File]::ReadAllText($file) } else { '' }
    if ($drive.Code -ne 0) {
        # Whether the program was still there makes all the difference: a console goes with its program.
        $held = if ($Process -is [Diagnostics.Process]) { $Process } else { $Process.Process }
        $state = if ($held.HasExited) { 'which has ended, with code 0x{0:X}' -f $held.ExitCode } else { 'which is running' }
        $told = if ($drive.TimedOut) { 'the driver was not done after 40 seconds' } else { "$screen $($drive.Errors)".Trim() }
        throw "the console of process $($Process.Id), $state, could not be driven: $told"
    }
    return $screen
}

# The programs of a name that belong to this section, however deep down they were started: Id,
# ParentId, CommandLine, Path, and Process (held open). $Pattern is matched against the command line.
function Get-OwnedProcesses([string]$FileName, [string]$Pattern = '') {
    $members = @($script:ProcessJob.ProcessIds())
    if (-not $members.Count) { return }
    foreach ($row in @(Get-CimInstance Win32_Process -Filter "Name='$FileName'")) {
        $commandLine = "$($row.CommandLine)"
        if ($members -notcontains [int]$row.ProcessId -or ($Pattern -and $commandLine -notmatch $Pattern)) { continue }
        $process = $script:ProcessJob.Open([int]$row.ProcessId)
        if (-not $process) { continue }
        # (The number could have gone to another member of the job since the list was made.)
        if ([math]::Abs(($process.StartTime - $row.CreationDate).TotalSeconds) -gt 1) { $process.Dispose(); continue }
        [pscustomobject]@{ Id = $process.Id; ParentId = [int]$row.ParentProcessId; CommandLine = $commandLine; Path = "$($row.ExecutablePath)"; Process = $process }
    }
}

# ================================================================ the controls of the window, in the steps of a script
# Every control a suite works with, by the identifier the program itself has for it (named() and scriptId
# in src\app and src\views, which stay when the wording changes), and the kind of step that chooses it.
# What a control says, and where it is, is written down in no suite.
$script:Controls = @{
    'about'           = 'menu'
    'build.restart'   = 'menu'
    'confirm'         = 'button'     # the button of a question that says yes
    'exit'            = 'menu'
    'history.boot'    = 'menu'
    'history.days.30' = 'menu'
    'history.disk'    = 'menu'
    'history.mothers' = 'tab'
    'page.retry'      = 'button'
    'process.end'     = 'menu'
    'process.endtree' = 'menu'
    'readout.bytes'   = 'menu'
    'readout.clock'   = 'menu'
    'readout.gpu'     = 'menu'
    'readout.ping'    = 'menu'
    'readout.pinghost' = 'menu'
    'readout.show'    = 'menu'
    'signin.start'    = 'menu'
    'taskmgr.replace' = 'menu'
    'tray.close'      = 'menu'
    'view.smooth'     = 'menu'
    'zoom.80'         = 'menu'
    'zoom.125'        = 'menu'
    'zoom.150'        = 'menu'
    'zoom.200'        = 'menu'
    # The pages. (With -Step failpage: the page is made to fail when it gets its next sample.)
    'page.processes'   = 'page'
    'page.performance' = 'page'
    'page.network'     = 'page'
    'page.services'    = 'page'
    'page.startup'     = 'page'
    'page.events'      = 'page'
    'page.counters'    = 'page'
    'page.find'        = 'page'
    'page.history'     = 'page'
    # The tabs of the details of a process.
    'details.overview'    = 'tab'
    'details.threads'     = 'tab'
    'details.modules'     = 'tab'
    'details.handles'     = 'tab'
    'details.network'     = 'tab'
    'details.environment' = 'tab'
    'details.security'    = 'tab'
    'details.windows'     = 'tab'
    # Lists, for the steps that turn the wheel over one or lead the pointer across its rows.
    'processes.table' = 'move'
    'services.table'  = 'move'
}
$script:IntoList = 200   # how far below the upper edge of a list its rows are, whatever its heading takes
# The step that chooses the control of that name: "menu:#history.disk". `Step`: another kind of step with it.
# `Value`: what such a step takes behind the name: "expect-says:#confirm,End 3 processes".
#
# For a list, which is a place: `Down` is how far below the first point in it something is done there, and
# `Value` what the step takes behind the place: "wheel:#processes.table,300,-3".
function Get-ControlStep([string]$Name, [string]$Step = '', [int]$Down = 0, [string]$Value = '') {
    if (-not $script:Controls.ContainsKey($Name)) { throw "there is no control '$Name' in the table of testlib.ps1" }
    $kind = $script:Controls[$Name]
    $called = "#$Name"
    if ($kind -eq 'move') { $called += ",$($script:IntoList + $Down)" }
    elseif ($Down) { throw "the control '$Name' is no list: nothing is below its first point" }
    if ($Step) { $kind = $Step }
    if ($Value) { $called += ",$Value" }
    return "${kind}:$called"
}

# ================================================================ waiting
# Asks again and again until the answer is yes; false when it never was.
function Wait-Until([scriptblock]$Condition, [double]$WaitSeconds = 10, [int]$PollMilliseconds = 200) {
    $waitClock = [Diagnostics.Stopwatch]::StartNew()
    for (;;) {
        if (& $Condition) { return $true }
        if ($waitClock.Elapsed.TotalSeconds -ge $WaitSeconds) { return $false }
        Start-Sleep -Milliseconds $PollMilliseconds
    }
}
# The window a program shows itself with. An error when it ends, or the time runs out, without one.
function Wait-MainWindow($Process, [double]$WaitSeconds = 20) {
    $waitClock = [Diagnostics.Stopwatch]::StartNew()
    for (;;) {
        $window = $Win::MainWindow($Process.Id)
        if ($window -ne $NoWindow) { return $window }
        if ($Process.HasExited) { throw ('the program ended with code 0x{0:X} before it had shown a window' -f $Process.ExitCode) }
        if ($waitClock.Elapsed.TotalSeconds -ge $WaitSeconds) { throw "the program showed no window within $WaitSeconds seconds" }
        Start-Sleep -Milliseconds 100
    }
}

# ================================================================ files and the registry
# A path as this shell means it, also for a file that does not exist yet. (.NET resolves a relative
# name against the folder the process was started in, not the current location.)
function Resolve-NewPath([string]$Path) { return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path) }

# A folder of this run's own, removed at the end.
function New-TestFolder([string]$Name) {
    $path = Join-Path $script:Suite.OutDir "$($script:Suite.Name)-$Name-$PID"
    Remove-Folder $path
    $null = New-Item -ItemType Directory -Force $path
    $null = $script:Suite.Folders.Add($path)
    return $path
}

# A sandbox for copies of the program (--sandbox): its folder, and where in it things lie. Every call
# makes a new one, empty but for the given lines of settings.
function New-Sandbox([string[]]$Settings = @()) {
    $script:Suite.Boxes++
    $root = New-TestFolder "box$($script:Suite.Boxes)"
    $name = Split-Path -Leaf $root
    $null = $script:Suite.KeyNames.Add($name)
    foreach ($key in @(Find-SandboxKeys $name)) { Remove-Item -LiteralPath $key -Recurse -Force }   # (of a run that was cut short)
    $data = Join-Path $root 'AppData\Task Warden'
    $box = [pscustomobject]@{ Root = $root; KeyName = $name; Data = $data; SettingsFile = (Join-Path $data 'settings.ini'); History = (Join-Path $data 'history') }
    if ($Settings.Count) {
        $null = New-Item -ItemType Directory -Force $data
        Set-Content -LiteralPath $box.SettingsFile -Encoding ascii -Value $Settings
    }
    return $box
}
# The registry keys that belong to a sandbox. The program names the key after the sandbox's folder;
# it may add to the name to keep two folders of one name apart.
function Find-SandboxKeys([string]$KeyName) {
    foreach ($key in @(Get-ChildItem -Path $script:TestKeyRoot -ErrorAction SilentlyContinue)) {
        if ($key.PSChildName -match "^$([regex]::Escape($KeyName))([^0-9]|$)") { "$($script:TestKeyRoot)\$($key.PSChildName)" }
    }
}
# Where a sandboxed copy keeps what would be HKEY_LOCAL_MACHINE\$Path or HKEY_CURRENT_USER\$Path.
function Get-SandboxKey($Sandbox, [ValidateSet('Machine', 'User')][string]$Part, [string]$Path) {
    $keys = @(Find-SandboxKeys $Sandbox.KeyName)
    $root = if ($keys.Count) { $keys[0] } else { "$($script:TestKeyRoot)\$($Sandbox.KeyName)" }
    return "$root\$Part\$Path"
}
# Writes a text value there, and refuses to write anywhere else.
function Set-SandboxValue([string]$Key, [string]$Name, [string]$Value) {
    if (-not $Key.StartsWith("$($script:TestKeyRoot)\")) { throw "$Key does not belong to a sandbox" }
    $opened = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($Key.Substring('HKCU:\'.Length))
    try { $opened.SetValue($Name, $Value) } finally { $opened.Dispose() }
}
# A registry value; nothing when it, or its key, is not there.
function Get-RegistryValue([string]$Key, [string]$Name) {
    $item = Get-Item -LiteralPath $Key -ErrorAction SilentlyContinue
    if ($item) { return $item.GetValue($Name, $null) }
}

# ================================================================ logs and pictures
# The lines of a text file that match, also while a program is writing it. (Wrap the call in @(...).)
function Get-LogLines([string]$Path, [string]$Pattern = '') {
    if (-not (Test-Path -LiteralPath $Path)) { return }
    foreach ($line in @(Get-Content -LiteralPath $Path -Encoding UTF8 -ErrorAction SilentlyContinue)) { if (-not $Pattern -or $line -match $Pattern) { $line } }
}
# The same once there are $Count of them. When they do not come in time that is an error, and it says
# which steps of the script behind the log found nothing: that is usually why. (Wrap it in @(...) too.)
function Wait-LogLines([string]$Path, [string]$Pattern, [int]$Count, [double]$WaitSeconds = 25) {
    if (-not (Wait-Until { @(Get-LogLines $Path $Pattern).Count -ge $Count } $WaitSeconds)) {
        $there = @(Get-LogLines $Path $Pattern).Count
        $lost = @(Get-FailedSteps $Path)
        $because = if ($lost.Count) { "; steps that found nothing: $($lost -join '; ')" } else { '' }
        throw "after $WaitSeconds seconds $(Split-Path -Leaf $Path) has $there of $Count lines like '$Pattern'$because"
    }
    Get-LogLines $Path $Pattern
}
# The lines of a log before the first one that matches, or with -After those behind it: for a log that
# one copy began and the next one went on with. (Without such a line: all of them, or none.)
function Get-Until([string]$Path, [string]$Pattern, [switch]$After) {
    $passed = $false
    foreach ($line in @(Get-LogLines $Path)) {
        if (-not $passed -and $line -match $Pattern) { $passed = $true; continue }
        if ($passed -eq [bool]$After) { $line }
    }
}
# One entry of a list as text; empty when the list is not that long. Negative counts from the end.
function Get-Entry($List, [int]$Index) {
    $all = @($List)
    if ($Index -lt 0) { $Index += $all.Count }
    if ($Index -ge 0 -and $Index -lt $all.Count) { return "$($all[$Index])" }
    return ''
}
# The steps of a scripted run (--do ... --log ...) that did not find what they name: a menu item, a
# button, a process. The copy leaves out the rest of the script then, and ends with a failure code. (A step
# that says itself that it may find nothing, "?page:#page.find", is none of these.)
function Get-FailedSteps([string]$LogPath) {
    $signs = '^UNKNOWN STEP: ', '^menu choice (NOT FOUND|DISABLED)', '^[a-z-]+\b.* -> (NOT FOUND|DISABLED|FAILED)', '^select .* -> pid 0$'
    foreach ($line in @(Get-LogLines $LogPath)) {
        if ($line -cmatch ($signs -join '|') -and $line -notmatch '\(and need not be there\)$') { $line }
    }
}
# A check for it at this point of a test. (Without one it is made at the end of the section, where only a
# step that failed is worth a line: see Add-RunResults.)
function Add-StepResult([string]$LogPath) {
    $failed = @(Get-FailedSteps $LogPath)
    Set-StepsJudged $LogPath
    Add-Result 'every step of the script found what it names' (@(Get-LogLines $LogPath).Count -and -not $failed.Count) ($failed -join '; ')
}
# The steps in this log need no other look: the test has judged them, or some are meant to find nothing.
function Set-StepsJudged([string]$LogPath) { $null = $script:Suite.Judged.Add($LogPath) }

# ================================================================ what the copies noticed about themselves
# A copy that was started with --timing <file> writes a report into that file when it ends. Two things
# in it are failures whatever the test was about, and nothing else would show them:
#   - "used without asking: x.dll": something called into a library that can be missing on a damaged
#     Windows without asking first whether it is there. Here it was. Where it is not, that call ends
#     the program (see src\core\common_dllpolicy.h).
#   - "clip faults: n": a part of the window was closed off while it was drawn and not opened again, or
#     the reverse, so that something can be missing from the picture.
# Start-App asks for the report of every copy that is driven, drawn off screen or timed, and
# Invoke-Section has them judged when the section is over. A copy that is ended by force leaves none:
# a test that is through with a copy closes it (Close-Owned), or leaves that to the end of the section.
# $StepsFile is where a copy that carries out a script writes what became of its steps.
function Watch-Copy($Copy, [string]$ReportFile, [string]$Name, [string]$StepsFile = '') {
    $null = $script:Suite.Watched.Add(@{ Copy = $Copy; File = $ReportFile; Name = $Name; Steps = $StepsFile })
}
# The file a copy will report into; empty for one that is not watched.
function Get-ReportFile($Copy) {
    foreach ($run in @($script:Suite.Watched)) { if ([object]::ReferenceEquals($run.Copy, $Copy)) { return $run.File } }
    return ''
}
# Reads the reports of the copies that have ended. The others are closed first, or with -EndedOnly left
# for later: for a test in which one copy takes over from another and will write over its report.
function Read-RunReports([switch]$EndedOnly) {
    foreach ($run in @($script:Suite.Watched)) {
        $closed = $true
        if (-not $run.Copy.HasExited) {
            if ($EndedOnly) { continue }
            $closed = Close-Owned $run.Copy
        }
        $script:Suite.Watched.Remove($run)
        $lost = @(if ($run.Steps -and $script:Suite.Judged -notcontains $run.Steps) { Get-FailedSteps $run.Steps })
        $null = $script:Suite.Reports.Add(@{ Name = $run.Name; Closed = $closed; Code = $run.Copy.ExitCode; Lines = @(Get-LogLines $run.File); Lost = $lost })
    }
}
# What is wrong according to one report: a line for each fault, or none.
function Find-ReportFaults([string[]]$Lines) {
    foreach ($line in $Lines) {
        if ($line -match 'used without asking: (\S+)') { "$($Matches[1]) used without asking" }
        elseif ($line -match '^clip faults: ([1-9]\d*)') { "$($Matches[1]) clip faults" }
    }
}
# The same for one copy that has ended, for scripts that keep no list of checks. Empty: nothing.
function Get-ReportProblem($Copy) {
    $file = Get-ReportFile $Copy
    if (-not $file) { return '' }
    $lines = @(Get-LogLines $file)
    if (-not $lines.Count) { return 'it left no report about its run' }
    return (@(Find-ReportFaults $lines) -join ', ')
}
function Add-RunResults {
    Read-RunReports
    $reports = @($script:Suite.Reports)
    $script:Suite.Reports.Clear()
    if (-not $reports.Count) { return }
    $stuck = @($reports | Where-Object { -not $_.Closed } | ForEach-Object { "$($_.Name) did not close when asked" })
    # (A copy that ended with a failure code, or by force, has a check of its own that says so.)
    $stuck += @($reports | Where-Object { $_.Closed -and -not $_.Lines.Count -and $_.Code -eq 0 } | ForEach-Object { "$($_.Name) left no report" })
    if ($stuck.Count) { Add-Result 'every copy of this section closes when asked and reports about its run' $false ($stuck -join '; ') }
    # A step that found nothing did nothing: what the test looked at after it was not what it meant to look at.
    $lost = @(foreach ($report in $reports) { foreach ($step in $report.Lost) { "$($report.Name): $step" } })
    if ($lost.Count) { Add-Result 'every step of the scripts of this section found what it names' $false ($lost -join '; ') }

    $read = @($reports | Where-Object { $_.Lines.Count })
    $unasked = 'no copy used a library of Windows without asking first whether it is there'
    $clipping = 'no copy left a part of its window closed off for drawing'
    if (-not $read.Count) {
        $names = @($reports | ForEach-Object { $_.Name }) -join ', '
        Add-Skip $unasked "no copy lived to report: $names"
        Add-Skip $clipping "no copy lived to report: $names"
        return
    }
    $told = "$($read.Count) of $($reports.Count) runs reported"
    $faults = @(foreach ($report in $read) { foreach ($fault in @(Find-ReportFaults $report.Lines)) { "$($report.Name): $fault" } })
    $calls = @($faults | Where-Object { $_ -match 'without asking$' } | Select-Object -Unique)
    $clips = @($faults | Where-Object { $_ -match 'clip faults$' })
    Add-Result $unasked ($calls.Count -eq 0) $(if ($calls.Count) { $calls -join '; ' } else { $told })
    $mute = @($read | Where-Object { -not @($_.Lines | Where-Object { $_ -match '^clip faults: \d' }).Count })
    if ($clips.Count) { Add-Result $clipping $false ($clips -join '; ') }
    elseif ($mute.Count) { Add-Skip $clipping 'this build of the program does not report it (there is no line "clip faults:")' }
    else { Add-Result $clipping $true $told }
}

# Is this a picture of something? A window that was never drawn is one colour, or two.
function Test-Picture([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path) -or -not (Get-Item -LiteralPath $Path).Length) { return $false }
    $bitmap = New-Object System.Drawing.Bitmap $Path
    try {
        $colours = @{}
        $across = 40   # looked at in as many places across as down
        foreach ($i in 0..($across - 1)) {
            $x = [int][math]::Floor(($i + 0.5) * $bitmap.Width / $across)
            foreach ($k in 0..($across - 1)) {
                $y = [int][math]::Floor(($k + 0.5) * $bitmap.Height / $across)
                $colours[$bitmap.GetPixel($x, $y).ToArgb()] = $true
            }
        }
        return $colours.Count -ge 4
    } finally { $bitmap.Dispose() }
}
# What the screen shows in a rectangle (left, top, right, bottom).
function Save-ScreenPicture([int[]]$Bounds, [string]$Path) {
    $bitmap = New-Object System.Drawing.Bitmap ($Bounds[2] - $Bounds[0]), ($Bounds[3] - $Bounds[1])
    try {
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        try { $graphics.CopyFromScreen($Bounds[0], $Bounds[1], 0, 0, $bitmap.Size) } finally { $graphics.Dispose() }
        $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally { $bitmap.Dispose() }
}
# What a window holds, also where it is covered.
function Save-WindowPicture([IntPtr]$Window, [string]$Path) {
    $bounds = $Win::Bounds($Window)
    if (-not $bounds -or $bounds[2] -le $bounds[0] -or $bounds[3] -le $bounds[1] -or $Win::IsIconic($Window)) {
        throw 'the window has no size to take a picture of (closed or minimized)'
    }
    $bitmap = New-Object System.Drawing.Bitmap ($bounds[2] - $bounds[0]), ($bounds[3] - $bounds[1])
    try {
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        try {
            $context = $graphics.GetHdc()
            try { $drawn = $Win::Print($Window, $context) } finally { $graphics.ReleaseHdc($context) }
        } finally { $graphics.Dispose() }
        if (-not $drawn) { throw 'Windows could not draw the window into a picture' }
        $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally { $bitmap.Dispose() }
}

# ================================================================ kernel trace sessions
# The names of the trace sessions running now that Task Warden can have started: its own, those of
# the capture from boot and its trials, and the one kernel logger session there is, which it falls
# back to. Only an administrator sees them all.
function Get-TraceSessions {
    $logman = Join-Path ([Environment]::GetFolderPath('System')) 'logman.exe'
    $list = Invoke-Program -Program $logman -Arguments @('query', '-ets')
    if ($list.Code -ne 0) { throw "logman could not list the trace sessions: $($list.Text) $($list.Errors)" }
    foreach ($line in $list.Lines) { if ($line -match '^(Task Warden .*?|TaskWarden\S*|NT Kernel Logger)\s{2,}') { $Matches[1].Trim() } }
}
# Why a trace cannot be made without disturbing one that is running; empty when it can. (The program's
# own sessions carry the number of their process, so copies that record do not get in each other's
# way. Windows' kernel logger is one for the whole computer: whoever starts it takes it away.)
function Get-TraceObstacle([string[]]$Sessions) {
    if ($Sessions -notcontains 'NT Kernel Logger') { return '' }
    return 'another tool records with Windows'' only kernel logger session (NT Kernel Logger): end it and run this again'
}
