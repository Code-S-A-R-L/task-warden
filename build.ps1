# Build script for Task Warden.
#   .\build.ps1                  -> Release build into .\build\release
#   .\build.ps1 -Config Debug    -> Debug build into .\build\debug
#   .\build.ps1 -Target tw       -> only that program
#   .\build.ps1 -Clean           -> throw the build folder away first
#   .\build.ps1 -Install         -> Release build, then install it to Program Files (asks for administrator rights once)
#   .\build.ps1 -Number          -> Release build to hand out: gives these sources a build number of their own
#   .\build.ps1 -CheckNumber     -> builds nothing: does buildnumber.txt belong to these sources? Exit code 0: yes, 1: no
#
# The build number tells whoever has a copy whether it is the latest. It belongs to sources, not to a
# computer: buildnumber.txt, which is committed with them, says which sources have it (by a fingerprint of
# them) and since when. Only -Number writes that file, for the builds that are handed out: when the
# sources are not those the number was given to, they get the next one. Commit the file together with
# them; -CheckNumber says whether that was done, and whoever builds that commit gets the same number.
#
# Every other build leaves the file alone. Made from the very sources that have the number, it carries it;
# made from others, it shows itself as that number with a mark: 66 + local changes (7f53bece24e5). The
# programs say all this in Settings > About, `tw version` and the file's properties.
#
# A build makes two pairs of programs. taskwarden.exe and tw.exe are the product. taskwarden-test.exe and
# tw-test.exe are the same with what the test suites need in them (src\hooks): they are not handed out, and
# nothing below but the build itself knows of them.
#
# Beside the programs lies SHA256SUMS.txt with the SHA-256 of each that is handed out. Whoever builds the same
# commit with the same compiler and Windows SDK (`tw version` names them) gets the same files and can compare.
#
# The symbols of each full Release build are kept in build\symbols\<number>, or \<number>-<fingerprint> for
# a build with a mark, so that the address in a crash note from it can be turned into a line of code.
#Requires -Version 5.1
[CmdletBinding(DefaultParameterSetName = 'Build')]
param(
    [Parameter(ParameterSetName = 'Build')][ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [Parameter(ParameterSetName = 'Build')][switch]$Clean,
    [Parameter(ParameterSetName = 'Build')][switch]$Install,
    [Parameter(ParameterSetName = 'Build')][switch]$Number,
    [Parameter(ParameterSetName = 'Build')][string]$Target = '',
    [Parameter(ParameterSetName = 'Check', Mandatory = $true)][switch]$CheckNumber
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$buildDir = Join-Path $root ("build\" + $Config.ToLowerInvariant())
$numberFile = Join-Path $root 'buildnumber.txt'
$programs = 'taskwarden.exe', 'tw.exe'   # what is handed out

if (($Install -or $Number) -and ($Config -ne 'Release' -or $Target)) {
    throw '-Install and -Number are for a whole Release build: leave out -Config and -Target.'
}

# ---- the compiler ------------------------------------------------------------------------------
# Puts the tools of an x64 developer prompt into this shell, unless it is one.
function Import-CompilerEnvironment {
    if ($env:VSCMD_VER) {
        if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
            throw "This developer prompt builds for '$env:VSCMD_ARG_TGT_ARCH', and Task Warden is x64 only. Use an x64 prompt, or an ordinary PowerShell."
        }
        return
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'vswhere.exe not found. Install Visual Studio Build Tools with the C++ workload.' }
    $vs = @(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath) | Select-Object -First 1
    if (-not $vs) { throw 'No Visual Studio installation with the C++ tools was found. Add the workload "Desktop development with C++".' }
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path -LiteralPath $vcvars)) { throw "vcvars64.bat not found at $vcvars" }
    $cmd = Join-Path ([Environment]::GetFolderPath('System')) 'cmd.exe'
    $variables = @(& $cmd /d /c "`"$vcvars`" >nul 2>&1 && set")
    if ($LASTEXITCODE -ne 0 -or -not ($variables -match '^VSCMD_VER=')) { throw "$vcvars could not set up the compiler. Run it in a command prompt to see why." }
    foreach ($line in $variables) {
        $i = $line.IndexOf('=')
        if ($i -gt 0) { Set-Item -LiteralPath ('Env:' + $line.Substring(0, $i)) -Value $line.Substring($i + 1) }
    }
    # Prefer the Ninja that ships with Visual Studio.
    $ninja = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
    if (Test-Path -LiteralPath (Join-Path $ninja 'ninja.exe')) { $env:PATH = "$ninja;$env:PATH" }
}

function Get-Compiler { return Get-Command cl.exe -CommandType Application | Select-Object -First 1 }

# What the programs are made with. The same sources give the same bytes only with the same tools, so a
# program says which these were.
function Get-ToolVersions {
    $v = (Get-Compiler).FileVersionInfo
    $sdk = [regex]::Match("$env:WindowsSDKVersion", '\d[\d.]*').Value
    if (-not $sdk) { $sdk = '(version not known)' }
    return "MSVC $($v.FileMajorPart).$($v.FileMinorPart).$($v.FileBuildPart).$($v.FilePrivatePart), Windows SDK $sdk"
}

# Runs CMake. Always, not only the first time: it costs a second when nothing has changed, and mends a
# folder in which it was interrupted.
function Invoke-Configure {
    $arguments = @('-S', $root, '-B', $buildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config")
    $cache = Join-Path $buildDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cache) {
        # A folder made with another compiler (Visual Studio was updated, say) or another kind of build
        # cannot be carried on with.
        $known = @{}
        foreach ($line in [IO.File]::ReadAllLines($cache)) {
            if ($line -match '^(CMAKE_CXX_COMPILER|CMAKE_GENERATOR):[A-Z]+=(.*)$') { $known[$Matches[1]] = $Matches[2] }
        }
        $compiler = (Get-Compiler).Source
        if ("$($known['CMAKE_CXX_COMPILER'])".Replace('/', '\') -ne $compiler -or "$($known['CMAKE_GENERATOR'])" -ne 'Ninja') {
            Write-Host 'The compiler is not the one this folder was made with: starting it anew.'
            Remove-Item -LiteralPath $cache -Force
            $files = Join-Path $buildDir 'CMakeFiles'
            if (Test-Path -LiteralPath $files) { Remove-Item -LiteralPath $files -Recurse -Force }
        }
    }
    if (-not (Test-Path -LiteralPath $cache)) { $arguments += '-DCMAKE_CXX_COMPILER=cl' }
    & cmake @arguments
    if ($LASTEXITCODE -ne 0) { throw 'CMake could not configure the build. Its messages are above; -Clean starts over.' }
}

# ---- the build number --------------------------------------------------------------------------
# A fingerprint of everything that decides what the programs are, this script included; those for the tests
# as well (src\hooks), so that a build that has a number has been tested with sources that have it. It is the same
# on every computer. So these do not count: line endings (they depend on how a copy of the repository was
# checked out), the folder the repository lies in, the case of file names, and the order in which Windows
# lists the files.
function Get-SourceFingerprint {
    $files = @(Get-ChildItem -LiteralPath (Join-Path $root 'src') -Recurse -File | Where-Object { @('.cpp', '.h') -contains $_.Extension }) +
             @(Get-ChildItem -LiteralPath (Join-Path $root 'res') -File | Where-Object { @('.rc', '.h', '.manifest', '.ico', '.cmake') -contains $_.Extension }) +
             @(Get-Item -LiteralPath (Join-Path $root 'CMakeLists.txt'), (Join-Path $root 'build.ps1'))
    $base = (Get-Item -LiteralPath $root).FullName
    $latin1 = [Text.Encoding]::GetEncoding(28591)   # one character per byte: any file goes through it and back unchanged
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        [string[]]$lines = foreach ($f in $files) {
            $bytes = [IO.File]::ReadAllBytes($f.FullName)
            if ($f.Extension -ne '.ico') { $bytes = $latin1.GetBytes($latin1.GetString($bytes).Replace("`r`n", "`n")) }
            # (Where the repository is the root of a drive, $base ends with the separator already.)
            $name = $f.FullName.Substring($base.Length).TrimStart('\').Replace('\', '/').ToLowerInvariant()
            $name + ' ' + [BitConverter]::ToString($sha.ComputeHash($bytes))
        }
        [Array]::Sort($lines, [StringComparer]::Ordinal)
        $all = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes(($lines -join "`n")))
    } finally {
        $sha.Dispose()
    }
    return [BitConverter]::ToString($all).Replace('-', '').Substring(0, 12).ToLowerInvariant()
}

function Get-UtcTime { return [DateTime]::UtcNow.ToString('yyyy-MM-dd HH:mm', [Globalization.CultureInfo]::InvariantCulture) + ' UTC' }

# What buildnumber.txt says: the number, the fingerprint of the sources that have it, and when they were
# first built. Number 0: there is no such file.
function Read-BuildNumber {
    $given = @{ number = 0; sources = ''; time = '' }
    if (-not (Test-Path -LiteralPath $numberFile)) { return $given }
    $said = @{ number = ''; sources = ''; time = '' }
    foreach ($line in [IO.File]::ReadAllLines($numberFile)) { if ($line -match '^(\w+)=(.*)$') { $said[$Matches[1]] = $Matches[2].Trim() } }
    $wanted = @{ number = '^[1-9]\d{0,4}$'; sources = '^[0-9a-f]{12}$'; time = '^\d{4}-\d\d-\d\d \d\d:\d\d UTC$' }
    foreach ($what in 'number', 'sources', 'time') {
        if ($said[$what] -notmatch $wanted[$what]) { throw "buildnumber.txt is damaged: its line '$what=' is missing or makes no sense. Take the file from the repository again." }
    }
    $given.number = [int]$said.number
    $given.sources = $said.sources
    $given.time = $said.time
    return $given
}

# When sources without a number of their own were first built here. Remembered (for the latest ones) in the
# build folder, so that building them again finds nothing to do.
function Get-FirstBuilt([string]$Sources) {
    $file = Join-Path $root 'build\local-build.txt'
    if (Test-Path -LiteralPath $file) {
        $said = [IO.File]::ReadAllText($file)
        if ($said -match '^sources=(\w+)\s+time=(\d[\d: -]+ UTC)\s*$' -and $Matches[1] -eq $Sources) { return $Matches[2] }
    }
    $now = Get-UtcTime
    [IO.File]::WriteAllText($file, "sources=$Sources`r`ntime=$now`r`n", [Text.Encoding]::ASCII)
    return $now
}

# What this build calls itself. `local`: the sources are not those the number was given to. `raised`: they
# get the next number with this build; it is written down once the build has succeeded.
function Get-BuildIdentity {
    $given = Read-BuildNumber
    $build = @{ number = $given.number; local = $false; raised = $false; sources = (Get-SourceFingerprint); time = $given.time }
    if ($build.sources -eq $given.sources) { return $build }
    if (-not $Number) {
        $build.local = $true
        $build.time = Get-FirstBuilt $build.sources
        return $build
    }
    $build.number++
    # The version in a file's properties has 16 bits for it.
    if ($build.number -gt 65535) { throw 'The build number has reached 65535, the largest a file can carry. Raise the version in CMakeLists.txt and delete buildnumber.txt.' }
    $build.raised = $true
    $build.time = Get-UtcTime
    return $build
}
# As the programs write it (buildText in src\core\buildinfo.cpp).
function Format-Build($Build) {
    if (-not $Build.number) { return "unnumbered build ($($Build.sources))" }
    if ($Build.local) { return "build $($Build.number) + local changes ($($Build.sources))" }
    return "build $($Build.number)"
}

function Save-BuildNumber($Build) {
    $text = "number=$($Build.number)`r`nsources=$($Build.sources)`r`ntime=$($Build.time)`r`n"
    # A new file put in the place of the old one: whoever reads it sees the one or the other, whole.
    $new = "$numberFile.new"
    [IO.File]::WriteAllText($new, $text, [Text.Encoding]::ASCII)
    if (Test-Path -LiteralPath $numberFile) { [IO.File]::Replace($new, $numberFile, [NullString]::Value) } else { [IO.File]::Move($new, $numberFile) }
}

function Write-BuildHeader($Build) {
    $header = @(
        '// Written by build.ps1 - do not edit.',
        '// The number is that of buildnumber.txt. LOCAL is 1 when it was given to other sources than these.',
        "#define TW_BUILD_NUMBER $($Build.number)",
        "#define TW_BUILD_LOCAL $([int]$Build.local)",
        '// When these sources were first built, not when this file was compiled.',
        "#define TW_BUILD_TIME `"$($Build.time)`"",
        "#define TW_BUILD_SOURCES `"$($Build.sources)`"",
        "#define TW_BUILD_TOOLS `"$(Get-ToolVersions)`"", '') -join "`r`n"
    $folder = Join-Path $buildDir 'generated'
    $null = New-Item -ItemType Directory -Force $folder
    $file = Join-Path $folder 'build_info.h'
    # Only when it differs: an unchanged header leaves the build with nothing to do.
    if (-not (Test-Path -LiteralPath $file) -or [IO.File]::ReadAllText($file) -ne $header) { [IO.File]::WriteAllText($file, $header, [Text.Encoding]::ASCII) }
}

# ---- what is kept of a build -------------------------------------------------------------------
# The SHA-256 of every program that is there, in the form that sha256sum -c reads. (So with line feeds
# alone: it would take a carriage return for a part of the file's name.)
$sumsFile = Join-Path $buildDir 'SHA256SUMS.txt'
function Write-Checksums {
    $lines = foreach ($name in $programs) {
        $path = Join-Path $buildDir $name
        if (Test-Path -LiteralPath $path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + $name }
    }
    [IO.File]::WriteAllText($sumsFile, (@($lines) -join "`n") + "`n", [Text.Encoding]::ASCII)
}

# Keeps the symbols of this build and of the 19 before it: of the numbered ones and of those with a mark
# apart, so that a day's work on the program does not push out the symbols of a build others have.
function Save-Symbols($Build) {
    $all = Join-Path $root 'build\symbols'
    $folder = Join-Path $all $(if ($Build.number -and -not $Build.local) { "$($Build.number)" } else { "$($Build.number)-$($Build.sources)" })
    $null = New-Item -ItemType Directory -Force $folder
    foreach ($name in 'taskwarden.pdb', 'tw.pdb') { Copy-Item -LiteralPath (Join-Path $buildDir $name) -Destination $folder -Force }
    $lastUsed = {   # (of the files, which keep their time when they are copied; a folder's own time says less)
        $times = @(Get-ChildItem -LiteralPath $_.FullName -File | ForEach-Object { $_.LastWriteTimeUtc.Ticks }) + [long]0
        ($times | Measure-Object -Maximum).Maximum
    }
    foreach ($kind in '^\d+$', '^\d+-[0-9a-f]{12}$') {
        Get-ChildItem -LiteralPath $all -Directory | Where-Object { $_.Name -match $kind } | Sort-Object $lastUsed -Descending | Select-Object -Skip 20 |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force }
    }
}

# Starts the program with these arguments, waits for its end, and returns @{ Code; Lines }: its exit code,
# and what it reports it has done, a line for each thing. It reports through a pipe, as a copy with
# administrator rights reports to the one that asked for it (src\core\machine_elevation.cpp): four numbers of
# 32 bits, lowest byte first - a mark, whether it failed, the bytes of the error message and those of the
# other lines - and then the two texts in UTF-8.
function Invoke-Reporting([string]$Program, [string[]]$Arguments) {
    $digits = New-Object byte[] 16
    $random = [Security.Cryptography.RandomNumberGenerator]::Create()
    try { $random.GetBytes($digits) } finally { $random.Dispose() }
    $name = 'TaskWarden-report-' + [BitConverter]::ToString($digits).Replace('-', '').ToLowerInvariant()
    # (With room for the report: it is read once the program has ended, and until then the pipe holds it.)
    $room = 1MB
    $pipe = New-Object System.IO.Pipes.NamedPipeServerStream $name, ([IO.Pipes.PipeDirection]::In), 1, ([IO.Pipes.PipeTransmissionMode]::Byte),
        ([IO.Pipes.PipeOptions]::Asynchronous), $room, 0
    try {
        $connected = $pipe.BeginWaitForConnection($null, $null)
        $process = Start-Process -FilePath $Program -ArgumentList ($Arguments + @('--report-pipe', $name)) -PassThru -Wait
        $bytes = [byte[]]@()
        if ($connected.AsyncWaitHandle.WaitOne(1000)) {
            $pipe.EndWaitForConnection($connected)
            $report = New-Object System.IO.MemoryStream
            $pipe.CopyTo($report)
            $bytes = $report.ToArray()
        }
    } finally { $pipe.Dispose() }
    $lines = @()
    $head = 16
    if ($bytes.Length -ge $head -and [BitConverter]::ToUInt32($bytes, 0) -eq 0x31525754) {
        $errorLength = [int][BitConverter]::ToUInt32($bytes, 8)
        $logLength = [int][BitConverter]::ToUInt32($bytes, 12)
        if ($head + $errorLength + $logLength -eq $bytes.Length) {
            $utf8 = [Text.Encoding]::UTF8
            $lines = @($utf8.GetString($bytes, $head + $errorLength, $logLength) -split "`n" | Where-Object { $_ })
            if ($errorLength) { $lines += 'error: ' + $utf8.GetString($bytes, $head, $errorLength) }
        }
    }
    return @{ Code = $process.ExitCode; Lines = $lines }
}

# One build at a time in this folder: two would write the same files. Windows lets go of the file when
# this script ends, however it ends.
function Wait-ForOtherBuild {
    $folder = Join-Path $root 'build'
    $null = New-Item -ItemType Directory -Force $folder
    $file = Join-Path $folder 'build.lock'
    $deadline = [DateTime]::UtcNow.AddMinutes(30)
    $told = $false
    while ($true) {
        try { return [IO.File]::Open($file, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None) }
        catch [IO.IOException] {
            if ([DateTime]::UtcNow -gt $deadline) { throw "Another build has been running here for half an hour ($file is in use)." }
            if (-not $told) { Write-Host 'Another build is running here; waiting for it to finish.'; $told = $true }
            Start-Sleep -Milliseconds 500
        }
    }
}

# ---- only looking at the number ----------------------------------------------------------------
if ($CheckNumber) {
    $code = 1
    try {
        $given = Read-BuildNumber
        $here = Get-SourceFingerprint
        if (-not $given.number) { "There is no buildnumber.txt, so these sources ($here) have no number." }
        elseif ($given.sources -eq $here) { "buildnumber.txt belongs to these sources: build $($given.number) ($here)."; $code = 0 }
        else { "buildnumber.txt does not belong to these sources: build $($given.number) was made from $($given.sources), and these are $here. '.\build.ps1 -Number' gives them a number." }
    } catch { $_.Exception.Message }
    exit $code
}

# ---- the build ---------------------------------------------------------------------------------
Import-CompilerEnvironment
if (-not (Get-Command cmake.exe -CommandType Application -ErrorAction SilentlyContinue)) { throw 'cmake.exe not found. Add "C++ CMake tools for Windows" to Visual Studio, or install CMake.' }

$lock = Wait-ForOtherBuild
try {
    $build = Get-BuildIdentity
    if ($Clean -and (Test-Path -LiteralPath $buildDir)) { Remove-Item -LiteralPath $buildDir -Recurse -Force }
    if (Test-Path -LiteralPath $sumsFile) { Remove-Item -LiteralPath $sumsFile -Force }   # (a build that fails leaves none that is wrong)
    Write-BuildHeader $build
    Invoke-Configure
    $arguments = @('--build', $buildDir)
    if ($Target) { $arguments += @('--target', $Target) }
    & cmake @arguments
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
    if ($Number -and (Get-SourceFingerprint) -ne $build.sources) { throw 'The sources were changed while they were being built: they have not been given a number. Build again.' }
    Write-Checksums
    if ($build.raised) { Save-BuildNumber $build }
    if ($Config -eq 'Release' -and -not $Target) { Save-Symbols $build }
} finally {
    $lock.Dispose()
}
Write-Host "Build OK -> $buildDir   ($(Format-Build $build), $($build.time))" -ForegroundColor Green
if ($build.raised) { Write-Host "buildnumber.txt says build $($build.number) now: commit it together with the sources." }
elseif ($Number) { Write-Host 'These sources had their number already: buildnumber.txt is as it was.' }

if ($Install) {
    # The program installs itself: it copies this build to Program Files, registers it, and moves
    # the Task Manager replacement and the sign-in entry over to the installed copy if they are in
    # use. Windows asks for administrator rights once.
    $installed = Invoke-Reporting (Join-Path $buildDir 'taskwarden.exe') @('--install')
    if ($installed.Lines.Count) { $installed.Lines | ForEach-Object { Write-Host "  $_" } }
    else { Write-Host '  (the program did not report what it has done)' }
    if ($installed.Code -ne 0) { throw "Install failed (exit code $($installed.Code))." }
    Write-Host 'Installed.' -ForegroundColor Green
}
