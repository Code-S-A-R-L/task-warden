# Tests what only a copy with administrator rights can do: naming the owners of other accounts'
# processes, and kernel event tracing (registry, files, connections), by the command line tool that is
# handed out. history-tests.ps1 -Elevated and security-tests.ps1 -Elevated have the rest;
# tools\tests\elevated-tests.ps1 runs all three.
#
# Run from an elevated PowerShell:   .\tools\tests\elevated-selftest.ps1
#
# What is traced is made here, on this computer: a file in a folder of this run, a key under
# HKCU\Software\TaskWardenTest and a connection from this script to itself (127.0.0.1). Nothing is
# sent anywhere, and nothing is left behind.
#
# What is not tested: a capture on the Events page. It takes a window with administrator rights, and no
# program takes a script from anybody when it has those. (What keeps the events and finds some of them is
# tested without: tests\events_test.cpp.)
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string]$OutDir = '', [switch]$FailOnSkip)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'testlib.ps1')
Assert-Elevated 'elevated-selftest.ps1'

# Reads a file, a registry key and a loopback connection over and over for as long as a program runs.
function Invoke-Activity($Until, [string]$File, [string]$KeyPath) {
    $listener = New-Object System.Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), 0
    $listener.Start()
    try {
        $port = $listener.LocalEndpoint.Port
        $data = New-Object byte[] 4096
        while (-not $Until.HasExited) {
            [IO.File]::WriteAllBytes($File, $data)
            $null = [IO.File]::ReadAllBytes($File)
            $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($KeyPath)
            $null = $key.GetValue('seen')
            $key.Dispose()
            $client = New-Object System.Net.Sockets.TcpClient
            $client.Connect([Net.IPAddress]::Loopback, $port)
            $server = $listener.AcceptTcpClient()
            $client.GetStream().Write($data, 0, $data.Length)
            $null = $server.GetStream().Read($data, 0, $data.Length)
            $client.Close(); $server.Close()
            Start-Sleep -Milliseconds 200
        }
    } finally { $listener.Stop() }
    return $port
}

$tests = @{}
$tests['owners'] = {
    $said = Invoke-Tw @('ps', '--json')
    $processes = @(foreach ($item in (ConvertFrom-Json $said.Text)) { $item })
    $hosts = @($processes | Where-Object { $_.name -eq 'svchost.exe' })
    $named = @($hosts | Where-Object { $_.user })
    Add-Result 'tw ps lists the processes of this machine' ($said.Code -eq 0 -and $processes.Count -ge 20) "$($processes.Count) processes"
    $most = $hosts.Count -gt 0 -and $named.Count -ge 0.9 * $hosts.Count
    Add-Result 'with administrator rights the service hosts have an owner, though they belong to other accounts' $most "$($named.Count) of $($hosts.Count)"
}
$tests['trace'] = {
    if ($traceTaken) { Add-Skip 'tw trace shows what this script does' $traceTaken; return }
    $file = Join-Path $script:Suite.Profile "traced-$PID.bin"
    $keyName = "traced-$PID"
    $null = $script:Suite.KeyNames.Add($keyName)
    Set-SandboxValue "$($script:TestKeyRoot)\$keyName" 'seen' 'yes'
    $out = Join-Path $script:Suite.Profile 'trace.txt'
    $trace = Start-Owned $tool @('trace', 'file', 'reg', 'net', '--pid', "$PID", '--seconds', '10', '--out', $out) -Window Hidden
    $port = Invoke-Activity $trace $file "Software\TaskWardenTest\$keyName"
    $lines = @(Get-LogLines $out)
    Add-Result 'the trace ends when its time is up' ($trace.ExitCode -eq 0) "exit $($trace.ExitCode), $($lines.Count) lines"
    Add-Result 'it has the file this script wrote and read, by name' (@($lines | Where-Object { $_ -match [regex]::Escape((Split-Path -Leaf $file)) }).Count -gt 0)
    Add-Result 'it has the registry key this script read, by name' (@($lines | Where-Object { $_ -match "\\$keyName\b" }).Count -gt 0)
    Add-Result 'it has the connection this script made to itself' (@($lines | Where-Object { $_ -match "127\.0\.0\.1.*\b$port\b" }).Count -gt 0) "port $port"
}

$code = 1
try {
    Open-Suite -Name 'elevated' -OutDir $OutDir
    $tool = Get-BuiltProgram $ShippedToolFile
    $sessionsBefore = @(Get-TraceSessions)
    $traceTaken = Get-TraceObstacle $sessionsBefore
    Invoke-Section 'the owners of processes' $tests['owners']
    Invoke-Section 'tw trace: files, registry and connections of this script' $tests['trace']
    ''
    $left = @(Get-TraceSessions | Where-Object { $sessionsBefore -notcontains $_ })
    Add-Result 'no trace session is left running' ($left.Count -eq 0) ($left -join ', ')
    Write-Summary
    $code = Get-ExitCode -FailOnSkip:$FailOnSkip
} finally { Close-Suite }
exit $code
