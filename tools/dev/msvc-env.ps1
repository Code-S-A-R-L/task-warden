# The Visual C++ tools, for the scripts under tools\ that need them. Dot-sourced by
# tools\tests\testlib.ps1, which says first where the repository is ($RepositoryRoot).
#
#   Get-MsvcEnvironment     the variables of an x64 developer prompt, as a table to hand to the
#                           programs that need them. The prompt a script runs in is left as it is.
#   Find-MsvcTool           full path of dumpbin.exe, cmake.exe, ...
#   Invoke-TestBuild        builds test programs: targets of CMakeLists.txt, in a build folder of their own
#   Build-Helper            the same for one of the programs the test suites work with; returns its path
#   Get-ProgramImports      which DLLs a program is linked to, how, and which functions it needs to start
#
# Visual Studio is found with vswhere, as build.ps1 finds it: wherever it is installed, and only one
# that has the C++ tools. In a developer prompt, that prompt's tools are used.
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'run-program.ps1')

$script:MsvcVariables = $null

function Find-VisualStudio {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'vswhere.exe not found. Install Visual Studio Build Tools with the C++ workload.' }
    $path = @(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath) | Select-Object -First 1
    if (-not $path) { throw 'No Visual Studio installation with the C++ tools was found.' }
    return $path
}

function Get-MsvcEnvironment {
    if ($script:MsvcVariables) { return $script:MsvcVariables }
    $variables = @{}
    if ($env:VSCMD_VER) {
        if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw "This developer prompt builds for '$env:VSCMD_ARG_TGT_ARCH'. Use an x64 one, or an ordinary PowerShell." }
        foreach ($entry in Get-ChildItem Env:) { $variables[$entry.Name] = $entry.Value }
    } else {
        $vs = Find-VisualStudio
        $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
        if (-not (Test-Path -LiteralPath $vcvars)) { throw "vcvars64.bat not found at $vcvars" }
        $cmd = Join-Path ([Environment]::GetFolderPath('System')) 'cmd.exe'
        foreach ($line in @(& $cmd /d /c "`"$vcvars`" >nul 2>&1 && set")) {
            $split = $line.IndexOf('=')
            if ($split -gt 0) { $variables[$line.Substring(0, $split)] = $line.Substring($split + 1) }
        }
        if (-not $variables.ContainsKey('VSCMD_VER')) { throw "$vcvars did not set up the compiler." }
        # The Ninja that ships with Visual Studio comes first, as in build.ps1.
        $variables['PATH'] = (Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja') + ';' + $variables['PATH']
    }
    $script:MsvcVariables = $variables
    return $variables
}

function Find-MsvcTool([string]$FileName) {
    $variables = Get-MsvcEnvironment
    foreach ($folder in "$($variables['PATH'])" -split ';') {
        $folder = $folder.Trim().Trim('"')
        if (-not $folder) { continue }
        try { $candidate = [IO.Path]::Combine($folder, $FileName) } catch { continue }   # (not every entry of a PATH is a path)
        if ([IO.File]::Exists($candidate)) { return $candidate }
    }
    throw "$FileName was not found among the Visual C++ tools."
}

# Runs one of those tools to its end and returns its exit code and what it printed.
function Invoke-MsvcTool([string]$FileName, [string[]]$Arguments, [string]$Folder = '') {
    $program = Find-MsvcTool $FileName
    return Invoke-Program -Program $program -Arguments $Arguments -Environment (Get-MsvcEnvironment) -Folder $Folder -TimeoutSeconds 1800
}

# ---------------------------------------------------------------- what is built for the tests
# CMakeLists.txt has all of it (TW_BUILD_TESTS): the console tests of the modules, and the programs the
# suites work with. It is made in a folder apart from the main build. No script here calls the compiler
# by itself, so what is tested against is made the way the product is.
$script:TestBuildFolder = Join-Path $script:RepositoryRoot 'build\coretests'
$script:TestBuildConfigured = $false

# One script at a time in that folder: suites may run side by side, and two builds in one folder get in
# each other's way. Windows lets go of the file when the script ends, however it ends.
function Open-TestBuild {
    $null = New-Item -ItemType Directory -Force $script:TestBuildFolder
    $file = "$($script:TestBuildFolder).lock"
    $clock = [Diagnostics.Stopwatch]::StartNew()
    for (;;) {
        try { return [IO.File]::Open($file, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None) }
        catch [IO.IOException] {
            if ($clock.Elapsed.TotalMinutes -gt 30) { throw "Another script has been building the test programs for half an hour ($file is in use)." }
            Start-Sleep -Milliseconds 500
        }
    }
}

# Gets that folder ready for building: once for every script that runs, so that a new source file is found.
# (When nothing has changed there is nothing to do, and it takes a second or two.)
function Initialize-TestBuild {
    if ($script:TestBuildConfigured) { return }
    $lock = Open-TestBuild
    try {
        # The build number header of the main build, if there is one (a build made here has no number otherwise).
        $generated = Join-Path $script:TestBuildFolder 'generated'
        $null = New-Item -ItemType Directory -Force $generated
        $header = Join-Path $script:RepositoryRoot 'build\release\generated\build_info.h'
        if (Test-Path -LiteralPath $header) { Copy-Item -LiteralPath $header -Destination $generated -Force }
        $configured = Invoke-MsvcTool 'cmake.exe' @('-S', $script:RepositoryRoot, '-B', $script:TestBuildFolder, '-G', 'Ninja',
            '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_CXX_COMPILER=cl', '-DTW_BUILD_TESTS=ON')
        if ($configured.Code -ne 0) { throw "CMake could not configure the build (code $($configured.Code)):`n$($configured.Text)$($configured.Errors)" }
    } finally { $lock.Dispose() }
    $script:TestBuildConfigured = $true
}

# Builds these targets. Returns what the build said and its exit code (see Invoke-Program).
function Invoke-TestBuild([string[]]$Targets, [string[]]$NinjaSwitches = @()) {
    Initialize-TestBuild
    $arguments = @('--build', $script:TestBuildFolder, '--target') + $Targets
    if ($NinjaSwitches.Count) { $arguments += @('--') + $NinjaSwitches }
    $lock = Open-TestBuild
    try { return Invoke-MsvcTool 'cmake.exe' $arguments } finally { $lock.Dispose() }
}

# The programs the test suites work with (their sources are in tools\tests\helpers): the name of the
# target, and the file it makes.
$script:HelperPrograms = @{ victim = 'victim.exe'; planted = 'planted.dll' }

# Returns the full path of the program, which is up to date then. One that cannot be built is an error,
# never an old file.
function Build-Helper([string]$Name) {
    $file = $script:HelperPrograms[$Name]
    if (-not $file) { throw "There is no helper program '$Name' (there are: $(@($script:HelperPrograms.Keys) -join ', '))." }
    $built = Invoke-TestBuild @($Name)
    $path = Join-Path $script:TestBuildFolder $file
    if ($built.Code -ne 0 -or -not (Test-Path -LiteralPath $path)) { throw "$file could not be built (cmake ended with code $($built.Code)):`n$($built.Text)$($built.Errors)" }
    return $path
}

# ---------------------------------------------------------------- what a program needs
# Which DLLs a program needs in order to start, and which it loads only when it first uses them:
# @{ Hard = names; Delayed = names; Functions = a table: name of a DLL of the first kind -> what is
# used of it }. The names of the DLLs are in lower case. An error when the program cannot be read or
# the answer cannot be right (every program imports something).
function Get-ProgramImports([string]$Path) {
    $dump = Invoke-MsvcTool 'dumpbin.exe' @('/nologo', '/imports', $Path)
    if ($dump.Code -ne 0) { throw "dumpbin could not read $Path (code $($dump.Code)): $($dump.Text)" }
    $hard = @(); $delayed = @(); $section = ''; $functions = @{}
    foreach ($line in $dump.Lines) {
        if ($line -match 'Section contains the following imports') { $section = 'hard' }
        elseif ($line -match 'Section contains the following delay load imports') { $section = 'delayed' }
        elseif ($line -match '^\s*Summary\s*$') { break }   # (the sizes of the file's sections follow, in lines that look much the same)
        elseif ($line -match '^\s{4}(\S+\.dll)\s*$') {
            $library = $Matches[1].ToLowerInvariant()
            if ($section -eq 'hard') { $hard += $library; if (-not $functions.ContainsKey($library)) { $functions[$library] = @() } }
            elseif ($section -eq 'delayed') { $delayed += $library }
        }
        # A function has a line of its own: a number, and its name or "Ordinal n".
        elseif ($section -eq 'hard' -and $hard.Count -and $line -match '^\s+(?:[0-9A-Fa-f]+\s+([A-Za-z_]\w*)|(Ordinal\s+\d+))\s*$') {
            $functions[$hard[-1]] += $(if ($Matches.ContainsKey(1)) { $Matches[1] } else { $Matches[2] })
        }
    }
    if (-not $hard.Count) { throw "dumpbin listed no imports for $Path; its output was not understood." }
    return @{ Hard = @($hard | Sort-Object -Unique); Delayed = @($delayed | Sort-Object -Unique); Functions = $functions }
}
