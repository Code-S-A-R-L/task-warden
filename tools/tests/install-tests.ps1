# Tests installing, updating, the Task Manager replacement, the sign-in entry and saved settings,
# without touching the real ones.
#
# Every copy here runs with --sandbox <folder>: it installs into that folder instead of Program
# Files, keeps its settings there, and uses a key under HKCU\Software\TaskWardenTest for what would
# be machine-wide and per-user registry settings. No administrator rights are needed and nothing of
# the real installation, of Ctrl+Shift+Esc or of your settings is read or changed. Each group works
# in a sandbox of its own, which is removed when it is done; windows of test copies show for a few
# seconds each and are never activated.
#
# What installs itself here is taskwarden-test.exe, with tw-test.exe: only they know of a sandbox. Their
# installer is that of the programs that are handed out, from the same object files; what a sandbox puts in
# the place of the real thing is where the folders and registry keys are, and what the two files are called
# (src\hooks\core_sandbox.cpp). The real places are looked at by tests\machine_test.cpp, and which tw.exe
# the program that is handed out takes for its own by tests\programs_test.cpp. That those files install
# themselves into the real Program Files is tried by nothing but .\build.ps1 -Install.
#
#   .\tools\tests\install-tests.ps1                       all groups
#   .\tools\tests\install-tests.ps1 -Only update,close    install | replacement | repair | settings | update |
#                                                         close | uninstall | former | namesake | tampered
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [string]$OutDir = '', [switch]$Keep, [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'install-tests.ps1'

$groups = @('install', 'replacement', 'repair', 'settings', 'update', 'close', 'uninstall', 'former', 'namesake', 'tampered')
$standInKey = 'SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\taskmgr.exe'
$appsKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall'
$runKey = 'Software\Microsoft\Windows\CurrentVersion\Run'

# Where things are in a sandbox once the program is installed there.
function Get-Place($Sandbox) {
    $folder = Join-Path $Sandbox.Root 'Program Files\Task Warden'
    return [pscustomobject]@{
        Folder   = $folder
        App      = Join-Path $folder $AppFile
        Tool     = Join-Path $folder $ToolFile
        Shortcut = Join-Path $Sandbox.Root 'Start Menu\Task Warden.lnk'
    }
}
# What Windows would run for Ctrl+Shift+Esc in place of Task Manager, and at sign-in.
function Get-StandIn($Sandbox) { return "$(Get-RegistryValue (Get-SandboxKey $Sandbox Machine $standInKey) 'Debugger')" }
function Get-SignIn($Sandbox, [string]$Name = 'Task Warden') { return "$(Get-RegistryValue (Get-SandboxKey $Sandbox User $runKey) $Name)" }

# Runs a copy that does its work and ends (the installer): @{ Code; Log = the lines it reported }.
function Invoke-Installer($Sandbox, [string[]]$Switches, [string]$Program = '') {
    $log = Join-Path $script:Suite.Profile 'install.log'
    Remove-Item -LiteralPath $log -ErrorAction SilentlyContinue
    $run = Start-App (@('--install-log', $log) + $Switches) -Sandbox $Sandbox -Program $Program
    if (-not $run.WaitForExit(60000)) {
        Stop-Owned $run
        return @{ Code = -1; Log = @('it took longer than a minute and was ended') }
    }
    return @{ Code = $run.ExitCode; Log = @(Get-LogLines $log) }
}
# The same as a step on the way to something else: anything but success ends the group.
function Install-Copy($Sandbox, [string[]]$Switches = @('--install')) {
    $run = Invoke-Installer $Sandbox $Switches
    if ($run.Code -ne 0) { throw "set-up: '$($Switches -join ' ')' ended with code $($run.Code): $($run.Log -join ' | ')" }
}

$tests = @{}
$tests['install'] = {
    $box = New-Sandbox
    $place = Get-Place $box
    $run = Invoke-Installer $box @('--install')
    Add-Result 'the installer finishes' ($run.Code -eq 0) "exit $($run.Code)"
    Add-Result 'it says which build it is' ((Get-Entry $run.Log 0) -match "build $build\b") (Get-Entry $run.Log 0)
    Add-Result 'both programs are in place' ((Test-Path -LiteralPath $place.App) -and (Test-Path -LiteralPath $place.Tool))
    $entry = Get-SandboxKey $box Machine "$appsKey\TaskWarden"
    $shown = "$(Get-RegistryValue $entry 'DisplayVersion')"
    Add-Result 'registered under Apps with its version and build number' ($shown -eq "$version.$build") $shown
    Add-Result 'the uninstall command names the installed copy' ((Get-RegistryValue $entry 'UninstallString') -eq "`"$($place.App)`" --uninstall")
    Add-Result 'Start menu shortcut written' (Test-Path -LiteralPath $place.Shortcut)
    Add-Result 'Ctrl+Shift+Esc is left with Task Manager when nobody asked' ((Get-StandIn $box) -eq '') ($run.Log -join ' | ')
    $told = (Invoke-Tw @('version') -Sandbox $box -Program $place.Tool).Lines
    Add-Result 'the installed command-line tool is the one that was built' ((Get-Entry $told 0) -eq $versionLine) (Get-Entry $told 0)
    $installed = Get-Entry @($told | Where-Object { $_ -match '^\s*installed\b' }) 0
    Add-Result 'and it knows the installed program for the same build, by the sources of both' ($installed -match '\bthe same build\b') $installed.Trim()
}

$tests['replacement'] = {
    $box = New-Sandbox
    $place = Get-Place $box
    $wanted = "`"$($place.App)`" --as-task-manager"
    Install-Copy $box @('--install', '--taskmgr', 'on')
    Add-Result 'asked for: Ctrl+Shift+Esc names the installed copy' ((Get-StandIn $box) -eq $wanted) (Get-StandIn $box)
    # A replacement and a sign-in entry that name a copy somewhere else (a build folder): installing moves them.
    Set-SandboxValue (Get-SandboxKey $box Machine $standInKey) 'Debugger' "`"$app`""
    Set-SandboxValue (Get-SandboxKey $box User $runKey) 'Task Warden' "`"$app`" --hidden"
    $run = Invoke-Installer $box @('--install')
    Add-Result 'a replacement that named another copy now names the installed one' ((Get-StandIn $box) -eq $wanted) (@($run.Log | Where-Object { $_ -match 'Ctrl' }) -join ' ')
    Add-Result 'a sign-in entry that named another copy now names the installed one' ((Get-SignIn $box) -eq "`"$($place.App)`" --hidden") (Get-SignIn $box)
    $run = Invoke-Installer $box @('--taskmgr-only', '--taskmgr', 'keep')
    Add-Result 'asked to leave it as it is, it is left as it is' ($run.Code -eq 0 -and (Get-StandIn $box) -eq $wanted) (Get-StandIn $box)
    $run = Invoke-Installer $box @('--taskmgr-only', '--taskmgr', 'off')
    Add-Result 'turned off: Ctrl+Shift+Esc is back with Task Manager, nothing uninstalled' ($run.Code -eq 0 -and (Get-StandIn $box) -eq '' -and (Test-Path -LiteralPath $place.App))
    # Another program that stands in for Task Manager is somebody's choice: it stays unless the user
    # asks for this one, and gets its place back when they change their mind.
    $theirs = "`"$(Join-Path ([Environment]::GetFolderPath('System')) 'cmd.exe')`" /k"
    Set-SandboxValue (Get-SandboxKey $box Machine $standInKey) 'Debugger' $theirs
    Install-Copy $box
    Add-Result 'another program that stands in for Task Manager is left alone when nobody asked' ((Get-StandIn $box) -eq $theirs) (Get-StandIn $box)
    Install-Copy $box @('--install', '--taskmgr', 'on')
    $taken = (Get-StandIn $box) -eq $wanted
    Install-Copy $box @('--taskmgr-only', '--taskmgr', 'off')
    Add-Result 'asked for, its place is taken, and given back when that is turned off' ($taken -and (Get-StandIn $box) -eq $theirs) (Get-StandIn $box)
    $run = Invoke-Installer $box @('--taskmgr-only', '--taskmgr', 'off')
    $kept = $run.Code -eq 1 -and (Get-StandIn $box) -eq $theirs
    Add-Result 'turned off while the other program has the place: that is refused, and the program keeps it' $kept "exit $($run.Code), $(Get-StandIn $box)"
    Install-Copy $box @('--install', '--taskmgr', 'on')
    $taken = (Get-StandIn $box) -eq $wanted
    Install-Copy $box @('--uninstall')
    Add-Result 'uninstalling gives the place back as well' ($taken -and (Get-StandIn $box) -eq $theirs) (Get-StandIn $box)
}

$tests['repair'] = {   # a replacement that names a copy which is gone: Ctrl+Shift+Esc would do nothing
    $box = New-Sandbox
    $place = Get-Place $box
    Install-Copy $box
    Set-SandboxValue (Get-SandboxKey $box Machine $standInKey) 'Debugger' "`"$($box.Root)\gone\$AppFile`""
    $run = Start-Scripted $box "wait:2500;options:;$(Get-ControlStep 'taskmgr.replace');settings:;wait:4000;options:;wait:60000" 'repair'
    $lines = @(Wait-LogLines $run.Log '^options:' 2)
    Add-Result 'the program notices it' ($lines[0] -match 'taskmgr=0 taskmgrBroken=1') $lines[0]
    Add-Result 'choosing the setting repairs it' ($lines[1] -match 'taskmgr=1 taskmgrBroken=0' -and (Get-StandIn $box) -eq "`"$($place.App)`" --as-task-manager") $lines[1]
    Add-StepResult $run.Log
}

$tests['settings'] = {   # the sign-in entry and saved settings, through the Settings menu
    $box = New-Sandbox
    $place = Get-Place $box
    # Settings kept under the program's former name: the first copy that runs in the sandbox must bring them along.
    $former = Join-Path $box.Root 'AppData\AppManager'
    $null = New-Item -ItemType Directory -Force $former
    Set-Content -LiteralPath (Join-Path $former 'settings.ini') -Encoding utf8 -Value @('# AppManager settings', 'compactRows=1')
    Install-Copy $box
    $signIn = "wait:2500;options:;$(Get-ControlStep 'signin.start');settings:;wait:1200;options:;"
    $run = Start-Scripted $box "${signIn}$(Get-ControlStep 'view.smooth');settings:;wait:800;$(Get-ControlStep 'zoom.125');settings:;wait:800;options:;wait:60000" 'settings1' -Program $place.App
    $lines = @(Wait-LogLines $run.Log '^options:' 3)
    Add-Result 'settings kept under the former name (AppManager) are carried over on the first run' ($lines[0] -match 'compact=1') $lines[0]
    $fresh = $lines[0] -match 'smooth=1' -and $lines[0] -match 'autostart=0' -and $lines[0] -match 'installedCopy=1'
    Add-Result 'starts with smooth scrolling on, no sign-in entry, as the installed copy' $fresh $lines[0]
    $entered = $lines[1] -match 'autostart=1' -and (Get-SignIn $box) -eq "`"$($place.App)`" --hidden"
    Add-Result 'Start when I sign in: the entry appears and names the installed copy' $entered "$(Get-SignIn $box); $($lines[1])"
    Add-Result 'Smooth scrolling: the menu item turns it off' ($lines[2] -match 'smooth=0') $lines[2]
    Add-Result 'Zoom: starts at 100%, and the menu item sets 125%' ($lines[0] -match ' zoom=100 ' -and $lines[2] -match ' zoom=125 ') $lines[2]
    Add-Result 'the notification area accepted the icon' ($lines[2] -match 'trayAdded=1') $lines[2]
    Add-StepResult $run.Log
    Add-Result 'it closes when asked, with exit code 0' ((Close-Owned $run.Copy) -and $run.Copy.ExitCode -eq 0) "exit $($run.Copy.ExitCode)"
    Add-Result 'the choices are in the settings file by then' (@(Get-LogLines $box.SettingsFile '^smoothScrolling=0').Count -eq 1 -and @(Get-LogLines $box.SettingsFile '^zoom=125').Count -eq 1)
    $run = Start-Scripted $box "${signIn}wait:60000" 'settings2' -Program $place.App
    $lines = @(Wait-LogLines $run.Log '^options:' 2)
    Add-Result 'the next start remembers them' ($lines[0] -match 'smooth=0' -and $lines[0] -match ' zoom=125 ') $lines[0]
    Add-Result 'Start when I sign in, again: the entry is removed' ($lines[1] -match 'autostart=0' -and (Get-SignIn $box) -eq '') $lines[1]
}

$tests['update'] = {   # while the installed copy is running
    $box = New-Sandbox
    $place = Get-Place $box
    Install-Copy $box
    # A different file to install: this build with a few bytes added at the end (still a valid program).
    $other = Join-Path $box.Root 'other-build'
    $null = New-Item -ItemType Directory -Force $other
    $otherApp = Join-Path $other $AppFile
    Copy-Item -LiteralPath $app -Destination $otherApp
    Copy-Item -LiteralPath $tool -Destination (Join-Path $other $ToolFile)
    $file = [IO.File]::Open($otherApp, [IO.FileMode]::Append)
    try { $file.Write([byte[]](1..64), 0, 64) } finally { $file.Dispose() }
    # The running copy says every two seconds how it sees things, for a minute, and then restarts into
    # the new build. A minute is a time-out: installing takes some seconds, and the copy looks for a
    # new build four times a minute. The copy that takes over is started with the same arguments and
    # goes on in the same log, below a line that says so. Nothing is read from the log before both
    # copies have ended, so it makes no difference when this script gets to run.
    $steps = 'wait:2000;options:;' * 30 + "$(Get-ControlStep 'build.restart');settings:;wait:60000"
    $run = Start-Scripted $box $steps 'update' -Program $place.App
    $report = Get-ReportFile $run.Copy
    $null = @(Wait-LogLines $run.Log '^options:' 1)
    $update = Invoke-Installer $box @('--install') $otherApp
    $told = @($update.Log | Where-Object { $_ -match [regex]::Escape($AppFile) }) -join ' '
    Add-Result 'the installer finishes although the installed copy is running' ($update.Code -eq 0) "exit $($update.Code): $told"
    Add-Result 'it says the running copy carries on' (@($update.Log | Where-Object { $_ -match 'running and carries on' }).Count -gt 0)
    Add-Result 'the new file is in place' ((Get-FileHash -LiteralPath $place.App).Hash -eq (Get-FileHash -LiteralPath $otherApp).Hash)
    Add-Result 'the copy that was running is still running' (-not $run.Copy.HasExited)
    # "Restart to use build N": a successor starts, the old copy leaves.
    $left = $run.Copy.WaitForExit(120000)
    Add-Result 'Restart to use the new build: the old copy leaves' ($left -and $run.Copy.ExitCode -eq 0) $(if ($left) { "exit $($run.Copy.ExitCode)" } else { 'it was still there after two minutes' })
    if (-not $left) { throw "the running copy did not restart; steps that found nothing: $(@(Get-FailedSteps $run.Log) -join '; ')" }
    Read-RunReports -EndedOnly   # (its successor writes a report of its own over this one)
    $null = Wait-Until { @(Get-OwnedProcesses $AppFile "--after $($run.Copy.Id)\b").Count -gt 0 } 10
    $next = @(Get-OwnedProcesses $AppFile "--after $($run.Copy.Id)\b")
    $from = @($next | ForEach-Object { $_.Path }) -join ', '
    Add-Result 'and one copy of the new build takes over, from the installed place' ($next.Count -eq 1 -and $from -eq $place.App) $from
    if (-not $next.Count) { throw 'no copy took over' }
    # It has told how it sees things (a wait with a time-out: what it told is read below). Then it goes, too.
    $takesOver = '^process \d+ takes over and goes on in this log$'
    $null = Wait-Until { @(Get-Until $run.Log $takesOver -After | Where-Object { $_ -match '^options:' }).Count -gt 0 } 30
    foreach ($copy in $next) { Watch-Copy $copy.Process $report 'update, the copy that took over' }
    Read-RunReports

    $old = @(Get-Until $run.Log $takesOver); $new = @(Get-Until $run.Log $takesOver -After)
    $seen = @($old | Where-Object { $_ -match '^options:' })
    $noticed = $seen.Count -gt 1 -and $seen[0] -match 'newer=0:' -and $seen[-1] -match "newer=1:$build\b"
    Add-Result 'the running copy notices the new build' $noticed "$(Get-Entry $seen 0) ... $(Get-Entry $seen -1)"
    $toasts = @($old | Where-Object { $_ -match 'has been installed. Restart' })
    Add-Result 'and says so' ($toasts.Count -gt 0) (Get-Entry $toasts -1)
    $first = Get-Entry @($new | Where-Object { $_ -match '^options:' }) 0
    Add-Result 'the copy that took over is the installed one, and knows of no newer build' ($first -match 'installedCopy=1 newer=0:') $first
    Install-Copy $box
    $names = @(Get-ChildItem -LiteralPath $place.Folder | ForEach-Object { $_.Name })
    Add-Result 'the next install clears away the copy that had stepped aside' (@($names | Where-Object { $_ -like '*.old-*' }).Count -eq 0) ($names -join ', ')
}

$tests['close'] = {   # the close button and the notification area
    $box = New-Sandbox
    $run = Start-Scripted $box 'wait:2500;close:;wait:60000' 'close1'
    Add-Result 'as it comes, the close button ends the program' ($run.Copy.WaitForExit(15000))
    Stop-Owned $run.Copy
    $steps = "wait:2500;$(Get-ControlStep 'tray.close');settings:;wait:700;close:;wait:1500;options:;wait:1500;$(Get-ControlStep 'exit');settings:;wait:60000"
    $run = Start-Scripted $box $steps 'close2'
    $lines = @(Wait-LogLines $run.Log '^options:' 1)
    Add-Result 'with "Close to notification area", closing hides the window and the program stays' ($lines[0] -match 'visible=0 closeToTray=1') $lines[0]
    Add-Result 'Exit Task Warden really ends it' ($run.Copy.WaitForExit(15000))
    Add-StepResult $run.Log
}

$tests['uninstall'] = {
    $box = New-Sandbox
    $place = Get-Place $box
    Install-Copy $box @('--install', '--taskmgr', 'on')
    Set-SandboxValue (Get-SandboxKey $box User $runKey) 'Task Warden' "`"$($place.App)`" --hidden"
    $entry = Get-SandboxKey $box Machine "$appsKey\TaskWarden"
    $there = (Test-Path -LiteralPath $entry) -and (Test-Path -LiteralPath $place.App) -and (Test-Path -LiteralPath $place.Tool) -and (Test-Path -LiteralPath $place.Shortcut)
    Add-Result 'test setup: everything an installation leaves is there' ($there -and (Get-StandIn $box) -ne '' -and (Get-SignIn $box) -ne '')
    $run = Invoke-Installer $box @('--uninstall')
    Add-Result 'the uninstaller finishes' ($run.Code -eq 0) "exit $($run.Code): $($run.Log -join ' | ')"
    Add-Result 'Ctrl+Shift+Esc is given back to Task Manager' ((Get-StandIn $box) -eq '') (Get-StandIn $box)
    Add-Result 'the entry under Apps is gone' (-not (Test-Path -LiteralPath $entry))
    Add-Result 'the sign-in entry is gone' ((Get-SignIn $box) -eq '') (Get-SignIn $box)
    $left = @($place.App, $place.Tool, $place.Shortcut | Where-Object { Test-Path -LiteralPath $_ })
    Add-Result 'the files and the shortcut are gone' ($left.Count -eq 0) ($left -join ', ')
}

# Puts an installation as the program with the former name (AppManager) made it into a sandbox: its two
# files, its entry under Apps, its shortcut, and Ctrl+Shift+Esc and signing in that name it. The
# program is a stand-in that does nothing when it is run, and says in its version resource whose it
# is: the installer looks at that, and at the entry, before it removes anything.
function New-FormerInstall($Sandbox, [string]$Publisher = 'AppManager', [string]$Company = 'AppManager') {
    # (Installed and removed once, so that the sandbox has its registry key and what follows can be written into it.)
    Install-Copy $Sandbox
    Install-Copy $Sandbox @('--uninstall')
    $folder = Join-Path $Sandbox.Root 'Program Files\AppManager'
    $former = [pscustomobject]@{
        Folder   = $folder
        App      = Join-Path $folder 'appmanager.exe'
        Tool     = Join-Path $folder 'am.exe'
        Shortcut = Join-Path $Sandbox.Root 'Start Menu\AppManager.lnk'
        Entry    = Get-SandboxKey $Sandbox Machine "$appsKey\AppManager"
    }
    $null = New-Item -ItemType Directory -Force $folder, (Split-Path -Parent $former.Shortcut)
    $source = @"
// $($former.App)
using System.Reflection;
[assembly: AssemblyTitle("AppManager")]
[assembly: AssemblyProduct("AppManager")]
[assembly: AssemblyCompany("$Company")]
[assembly: AssemblyFileVersion("1.0.0.1")]
static class Program { static void Main() { } }
"@
    Add-Type -TypeDefinition $source -OutputAssembly $former.App -OutputType WindowsApplication
    Copy-Item -LiteralPath $former.App -Destination $former.Tool
    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($former.Shortcut)
    $shortcut.TargetPath = $former.App
    $shortcut.Save()
    Set-SandboxValue $former.Entry 'DisplayName' 'AppManager'
    Set-SandboxValue $former.Entry 'Publisher' $Publisher
    Set-SandboxValue $former.Entry 'InstallLocation' $folder
    Set-SandboxValue $former.Entry 'UninstallString' "`"$($former.App)`" --uninstall"
    Set-SandboxValue (Get-SandboxKey $Sandbox Machine $standInKey) 'Debugger' "`"$($former.App)`""
    Set-SandboxValue (Get-SandboxKey $Sandbox User $runKey) 'AppManager' "`"$($former.App)`" --hidden"
    return $former
}
$tests['former'] = {   # upgrading from an installation made under the former name (AppManager)
    $box = New-Sandbox
    $place = Get-Place $box
    $former = New-FormerInstall $box
    $run = Invoke-Installer $box @('--install')
    Add-Result 'the installer finishes' ($run.Code -eq 0) "exit $($run.Code)"
    Add-Result 'Ctrl+Shift+Esc, which named the old copy, names the new one' ((Get-StandIn $box) -eq "`"$($place.App)`" --as-task-manager") (Get-StandIn $box)
    $carried = (Get-SignIn $box) -eq "`"$($place.App)`" --hidden" -and (Get-SignIn $box 'AppManager') -eq ''
    Add-Result 'the sign-in entry is carried over to the new name and the new copy' $carried (Get-SignIn $box)
    $left = @($former.Folder, $former.Entry, $former.Shortcut | Where-Object { Test-Path -LiteralPath $_ })
    $told = "$(if ($left.Count) { "left: $($left -join ', '). " })$(@($run.Log | Where-Object { $_ -match 'former' }) -join ' ')"
    Add-Result 'the old folder, its entry under Apps and its shortcut are gone' ($left.Count -eq 0) $told
}

$tests['namesake'] = {   # another maker's program that happens to be called AppManager is not ours to remove
    $cases = @(
        @{ what = 'whose entry under Apps names another publisher'; differs = @{ Publisher = 'Somebody Else' } }
        @{ what = 'whose program file says it is another company''s'; differs = @{ Company = 'Somebody Else' } }
    )
    foreach ($case in $cases) {
        $box = New-Sandbox
        $differs = $case.differs
        $other = New-FormerInstall $box @differs
        $run = Invoke-Installer $box @('--install')
        $gone = @($other.App, $other.Tool, $other.Shortcut, $other.Entry | Where-Object { -not (Test-Path -LiteralPath $_) })
        if ((Get-StandIn $box) -ne "`"$($other.App)`"") { $gone += "Ctrl+Shift+Esc, which is now '$(Get-StandIn $box)'" }
        if ((Get-SignIn $box 'AppManager') -ne "`"$($other.App)`" --hidden") { $gone += 'its sign-in entry' }
        $said = @($run.Log | Where-Object { $_ -match 'AppManager.*left alone' })
        $told = "exit $($run.Code)$(if ($gone.Count) { "; gone or changed: $($gone -join ', ')" }); $(Get-Entry $said 0)"
        Add-Result "an AppManager $($case.what) keeps everything it has, and the report says so" ($run.Code -eq 0 -and -not $gone.Count -and $said.Count -gt 0) $told
    }
}

$tests['tampered'] = {   # a command-line tool beside the program that is not the one it was built with
    $box = New-Sandbox
    $place = Get-Place $box
    $folder = Join-Path $box.Root 'tampered'
    $null = New-Item -ItemType Directory -Force $folder
    $copy = Join-Path $folder $AppFile
    Copy-Item -LiteralPath $app -Destination $copy
    Copy-Item -LiteralPath $tool -Destination $folder
    $file = [IO.File]::Open((Join-Path $folder $ToolFile), [IO.FileMode]::Append)
    try { $file.WriteByte(0) } finally { $file.Dispose() }
    $run = Invoke-Installer $box @('--install') $copy
    $check = "a $ToolFile that is not the one the program was built with is not installed, and the report says why"
    if (@($run.Log | Where-Object { $_ -match 'nothing to check it against' }).Count) { Add-Skip $check "this build does not know which $ToolFile belongs to it"; return }
    $said = @($run.Log | Where-Object { $_ -match "$([regex]::Escape($ToolFile)).*was not installed" })
    Add-Result $check ($run.Code -eq 0 -and $said.Count -gt 0 -and -not (Test-Path -LiteralPath $place.Tool)) "exit $($run.Code): $($run.Log -join ' | ')"
    Add-Result 'the program itself is installed all the same' (Test-Path -LiteralPath $place.App)
}

$titles = @{
    install = 'install into an empty sandbox'; replacement = 'the Task Manager replacement'
    repair = 'a replacement that names a copy which is gone (Ctrl+Shift+Esc would do nothing)'
    settings = 'the sign-in entry and saved settings, through the Settings menu'; update = 'updating while the installed copy is running'
    close = 'the close button and the notification area'; uninstall = 'uninstall'; former = 'upgrading from an installation made under the former name (AppManager)'
    namesake = 'another maker''s program that is called AppManager as well'; tampered = 'a command-line tool that does not belong to the program'
}

$code = 1
try {
    $chosen = @(Select-Groups $Only $groups $groups)
    Open-Suite -Name 'install' -OutDir $OutDir -Keep:$Keep
    $app = Get-BuiltProgram $AppFile
    $tool = Get-BuiltProgram $ToolFile
    # The version and build number every check goes by: what the programs under test say themselves. (A
    # build of sources without a number of their own says more behind it: "build 66 + local changes (...)".)
    $versionLine = Get-Entry (Invoke-Tw @('version') -Program $tool).Lines 0
    if ($versionLine -notmatch '^tw (\d+(?:\.\d+)+) build (\d+)') { throw "'tw version' does not say which version and build it is: '$versionLine'" }
    $version = $Matches[1]
    $build = [int]$Matches[2]
    foreach ($group in $groups) { if ($chosen -contains $group) { Invoke-Section $titles[$group] $tests[$group] } }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
