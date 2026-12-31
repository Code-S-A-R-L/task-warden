# Running a program and reading what it says. Dot-sourced by msvc-env.ps1, and so by testlib.ps1.
#
#   Join-Arguments          a list of arguments as one command line, quoted the way Windows programs read it
#   Invoke-Program          runs a console program to its end: exit code, output, errors
#   Invoke-StreamedProgram  the same for a long one: hands its output on line by line as it comes
#
# Start-Process and the call operator are not used for this. The first puts no quotes around paths
# with spaces; and Windows PowerShell 5.1 turns what a program writes to its error stream into
# errors of the script.
Set-StrictMode -Version Latest

# The job that owns what is started (see ProcessJob in tools\tests\testlib.cs), while a script has one open.
$script:ProcessJob = $null

function Join-Arguments([string[]]$Parts) {
    $quoted = foreach ($part in $Parts) {
        if ($part -ne '' -and $part -notmatch '[\s"]') { $part; continue }
        # A quote inside is escaped, and backslashes are doubled where a quote follows them.
        $text = ($part -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1'
        '"' + $text + '"'
    }
    return (@($quoted) -join ' ')
}

function Get-WindowsPowerShell { return (Join-Path ([Environment]::GetFolderPath('System')) 'WindowsPowerShell\v1.0\powershell.exe') }

function Start-ConsoleProgram([string]$Program, [string[]]$Arguments, [hashtable]$Environment, [string]$Folder) {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $Program
    $start.Arguments = Join-Arguments $Arguments
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $true   # closed at once: a program that asks something gets no answer, rather than waiting for one
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = New-Object System.Text.UTF8Encoding $false
    $start.StandardErrorEncoding = New-Object System.Text.UTF8Encoding $false
    if ($Folder) { $start.WorkingDirectory = $Folder }
    foreach ($name in @($Environment.Keys)) { $start.EnvironmentVariables[$name] = [string]$Environment[$name] }
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $start
    $null = $process.Start()
    if ($script:ProcessJob) { $script:ProcessJob.Add($process) }
    $process.StandardInput.Close()
    return $process
}

# The result has Code (-1 when it had to be ended), TimedOut, Text and Errors (what it wrote to its
# two streams), and Lines (the lines of Text that are not empty, always a list).
function Invoke-Program {
    param([Parameter(Mandatory = $true)][string]$Program, [string[]]$Arguments = @(), [int]$TimeoutSeconds = 60, [hashtable]$Environment = @{}, [string]$Folder = '')
    $process = Start-ConsoleProgram $Program $Arguments $Environment $Folder
    try {
        $output = $process.StandardOutput.ReadToEndAsync()
        $errors = $process.StandardError.ReadToEndAsync()
        $finished = $process.WaitForExit($TimeoutSeconds * 1000)
        if (-not $finished) {
            $process.Kill()
            $null = $process.WaitForExit(5000)
        }
        # (A program it started may still hold its streams open: do not wait for that one for ever.)
        $text = if ($output.Wait(5000)) { $output.Result } else { '' }
        $complaint = if ($errors.Wait(5000)) { $errors.Result } else { '' }
        return [pscustomobject]@{
            Code     = $(if ($finished) { $process.ExitCode } else { -1 })
            TimedOut = -not $finished
            Text     = $text
            Errors   = $complaint
            Lines    = @($text -split '\r?\n' | Where-Object { $_ -ne '' })
        }
    } finally { $process.Dispose() }
}

# Calls $OnLine with every line the program writes, to either stream; what that puts out is passed on.
# Afterwards $script:StreamedCode holds the exit code, or -1 when the program was ended, with
# everything it had started, because it took longer than allowed.
$script:StreamedCode = 0
function Invoke-StreamedProgram {
    param([Parameter(Mandatory = $true)][string]$Program, [string[]]$Arguments = @(), [Parameter(Mandatory = $true)][int]$TimeoutSeconds,
          [Parameter(Mandatory = $true)][scriptblock]$OnLine, [hashtable]$Environment = @{}, [string]$Folder = '')
    $outer = $script:ProcessJob
    $own = New-Object TaskWardenTools.ProcessJob -ArgumentList $true, ([uint64]0)
    $process = $null
    $script:StreamedCode = -1
    try {
        $script:ProcessJob = $own
        $process = Start-ConsoleProgram $Program $Arguments $Environment $Folder
        $readers = @($process.StandardOutput, $process.StandardError)
        $pending = @($readers[0].ReadLineAsync(), $readers[1].ReadLineAsync())
        $streamClock = [Diagnostics.Stopwatch]::StartNew()
        while ($pending[0] -or $pending[1]) {
            $idle = $true
            foreach ($i in 0, 1) {
                if (-not $pending[$i] -or -not $pending[$i].IsCompleted) { continue }
                $idle = $false
                $line = $pending[$i].Result
                if ($null -eq $line) { $pending[$i] = $null; continue }   # the end of this stream
                & $OnLine $line
                $pending[$i] = $readers[$i].ReadLineAsync()
            }
            if ($streamClock.Elapsed.TotalSeconds -gt $TimeoutSeconds) { return }   # (the job ends it, below)
            if ($idle) { Start-Sleep -Milliseconds 50 }
        }
        if ($process.WaitForExit(10000)) { $script:StreamedCode = $process.ExitCode }
    } finally {
        $script:ProcessJob = $outer
        $null = $own.EndAll(10000)
        $own.Dispose()
        if ($process) { $process.Dispose() }
    }
}
