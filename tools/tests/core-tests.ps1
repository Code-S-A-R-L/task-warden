# Builds and runs the console test programs of the core modules: every tests\*_test.cpp, as CMake
# builds them with -DTW_BUILD_TESTS=ON (in build\coretests, apart from the main build).
#
# They change nothing on the machine: what they create lies in folders and registry keys of their own
# and is removed again (tests\harness.h says how). No window opens and no rights are needed.
#
#   .\tools\tests\core-tests.ps1                    all of them
#   .\tools\tests\core-tests.ps1 -Only history,png  some of them, by the name before _test
#   .\tools\tests\core-tests.ps1 -All               also the cases the programs leave out by default (each says why:
#                                                   one needs the network, one compares with a moving target)
# Exit code: 0 when every program passed, 1 otherwise. A program that is not built, or that a test
# source has no build rule for, counts as failed: nothing is left out quietly.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string[]]$Only = @(), [switch]$All, [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-NotElevated 'core-tests.ps1'

$code = 1
try {
    Open-Suite -Name 'core'
    Initialize-TestBuild
    $buildDir = $script:TestBuildFolder

    # What the build knows: the test programs it has a rule for, name -> path.
    $programs = @{}
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $buildDir 'build.ninja'))) {
        # (In Ninja's files a $ goes before a character that would mean something else.)
        if ($line -notmatch '^build ((?:[^ :|$]|\$.)*?(\w+)_test\.exe)[ :|]') { continue }
        $name = $Matches[2]
        $programs[$name] = [IO.Path]::Combine($buildDir, ($Matches[1] -replace '\$(.)', '$1').Replace('/', '\'))
    }
    $sources = @(Get-ChildItem -LiteralPath (Join-Path $script:RepositoryRoot 'tests') -Filter '*_test.cpp' -File | ForEach-Object { $_.BaseName -replace '_test$', '' })
    $names = @(@($programs.Keys) + $sources | Sort-Object -Unique)
    if (-not $names.Count) { throw 'neither the build nor the tests folder has a test program' }
    $names = @(Select-Groups $Only $names $names)

    '--- building ---'
    $targets = @($names | Where-Object { $programs.ContainsKey($_) } | ForEach-Object { "${_}_test" })
    $unbuilt = @()
    if ($targets.Count) {
        # (Every program that can be built is built, so that one that does not compile hides no other.)
        $built = Invoke-TestBuild $targets @('-k', '0')
        $built.Lines | Where-Object { $_ -match '\bwarning\b' } | Select-Object -Unique -First 20
        if ($built.Code -ne 0) {
            $built.Lines | Where-Object { $_ -match '\berror\b|^FAILED' } | Select-Object -Unique -First 60
            if (-not @($built.Lines | Where-Object { $_ -match '\berror\b' }).Count) { $built.Lines | Select-Object -Last 30; $built.Errors }
            # What Ninja would still have to make (asked with a dry run) is missing, or from older sources.
            $rest = Invoke-TestBuild $targets @('-k', '0', '-n')
            $unbuilt = @($targets | Where-Object { $rest.Text -match "\b$_\.exe\b" })
        }
    }
    $switches = @()
    if ($All) { $switches += '--all' }

    foreach ($name in $names) {
        ''
        "--- ${name}_test ---"
        if (-not $programs.ContainsKey($name)) { Add-Result "${name}_test passes" $false "tests\${name}_test.cpp is there, but CMake builds no such program"; continue }
        if ($unbuilt -contains "${name}_test" -or -not (Test-Path -LiteralPath $programs[$name])) { Add-Result "${name}_test passes" $false 'it could not be built'; continue }
        Invoke-StreamedProgram -Program $programs[$name] -Arguments $switches -TimeoutSeconds 1800 -Folder $script:Suite.Profile -OnLine { param($line) $line }
        switch ($script:StreamedCode) {
            0       { Add-Result "${name}_test passes" $true }
            4       { Add-Skip "${name}_test" 'nothing in it could be checked on this machine' }
            (-1)    { Add-Result "${name}_test passes" $false 'it took longer than half an hour and was ended' }
            default { Add-Result "${name}_test passes" $false ('exit code 0x{0:X}' -f $script:StreamedCode) }
        }
    }
    if (-not @($Only).Count) {
        ''
        '--- the rescue console by itself ---'
        # Nothing to run: the build links the console's one source file with these two libraries only.
        $linked = Invoke-TestBuild @('rescue_alone')
        $told = Get-Entry @($linked.Lines | Where-Object { $_ -match '\berror\b' }) 0
        Add-Result 'the rescue console needs nothing but ntdll, kernel32 and its own code' ($linked.Code -eq 0) $told
    }
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
