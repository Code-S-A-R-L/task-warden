# Renders every page of Task Warden in every graphics tier and builds one local page to compare them:
#   standard graphics  - own renderer, GDI text, native edit control and menus
#   safe graphics      - entered automatically when GDI cannot supply a DC, bitmap or font
#   single fallbacks   - only the edit control, or only the menu, is unavailable
#   console            - no window can be created at all: the rescue console, in the same process
# The failures are simulated with the --debug-fail switch of the test program, so the real fallback code runs.
#   .\tools\dev\gallery.ps1            (writes build\gallery\index.html and opens it)
#   .\tools\dev\gallery.ps1 -NoOpen
#
# All of it is drawn offscreen but the console, which is on the screen for about ten seconds. The
# copies have a profile of their own: your settings are neither read nor written. In -OutDir only the
# files this script makes are replaced. Exit code 1 when a picture could not be made or the console
# did not come up.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [string]$OutDir = '',
    [ValidatePattern('^\d+x\d+$')][string]$Size = '1280x820',
    [ValidateRange(1, 32)][int]$Parallel = 6,
    [switch]$NoOpen
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')
Assert-NotElevated 'gallery.ps1'

# ---------------------------------------------------------------- what to render
$pages = @(
    @{ id = 'processes';   title = 'Processes (tree)';      args = @('--mode', 'tree') },
    @{ id = 'apps';        title = 'Processes (apps)';      args = @('--mode', 'apps') },
    @{ id = 'details';     title = 'Process details';       args = @('--select', 'explorer.exe', '--details', 'Threads') },
    @{ id = 'performance'; title = 'Performance';           args = @('--page', 'Performance') },
    @{ id = 'network';     title = 'Network';               args = @('--page', 'Network') },
    @{ id = 'services';    title = 'Services';              args = @('--page', 'Services') },
    @{ id = 'startup';     title = 'Startup';               args = @('--page', 'Startup') },
    @{ id = 'events';      title = 'Events (sample data)';  args = @('--page', 'Events') },
    @{ id = 'counters';    title = 'Counters';              args = @('--page', 'Counters') },
    @{ id = 'find';        title = 'Find';                  args = @('--page', 'Find') },
    @{ id = 'light';       title = 'Performance, light theme'; args = @('--page', 'Performance', '--theme', 'light') }
)
$typeFilter = 'wait:2500;key:ctrl+f;char:svch;wait:1200'
$openMenu = 'wait:2500;select:explorer.exe;wait:300;key:apps;wait:600'

function New-Shot([string]$Name, [string[]]$Arguments, [string]$Steps = '') {
    if ($Arguments -notcontains '--theme') { $Arguments = @('--theme', 'dark') + $Arguments }
    return @{ name = $Name; arguments = $Arguments; steps = $Steps; file = ''; copy = $null; clock = $null; problem = '' }
}
$shots = @(
    foreach ($page in $pages) {
        New-Shot "std_$($page.id)" $page.args
        New-Shot "safe_$($page.id)" ($page.args + @('--debug-fail', 'gdi'))
    }
    New-Shot 'std_typing' @() $typeFilter
    New-Shot 'safe_typing' @('--debug-fail', 'gdi') $typeFilter
    New-Shot 'safe_menu' @('--debug-fail', 'gdi') $openMenu
    New-Shot 'only_edit' @('--debug-fail', 'edit') $typeFilter
    New-Shot 'only_menu' @('--debug-fail', 'menu') $openMenu
)

# ---------------------------------------------------------------- render, several at a time
function Start-Shot($Shot, [string]$PictureSize) {
    $arguments = @('--screenshot', $Shot.file, '--size', $PictureSize, '--scale', '1', '--delay', '4000') + $Shot.arguments
    if ($Shot.steps) { $arguments += @('--do', $Shot.steps) }
    $Shot.clock = [Diagnostics.Stopwatch]::StartNew()
    $Shot.copy = Start-App $arguments
}
# Waits until at most $Limit of these are still being made, and notes what became of the others.
function Wait-Shots($Started, [int]$Limit) {
    for (;;) {
        $open = @($Started | Where-Object { -not $_.copy.HasExited })
        foreach ($shot in $open) { if ($shot.clock.Elapsed.TotalSeconds -gt 60) { $shot.problem = 'took longer than a minute'; Stop-Owned $shot.copy } }
        if ($open.Count -le $Limit) { return }
        Start-Sleep -Milliseconds 150
    }
}
function Get-ShotProblem($Shot) {
    if ($Shot.problem) { return $Shot.problem }
    if ($Shot.copy.ExitCode -ne 0) { return ('exit code 0x{0:X}' -f $Shot.copy.ExitCode) }
    if (-not (Test-Picture $Shot.file)) { return 'no picture, or an empty one' }
    return Get-ReportProblem $Shot.copy   # (what the copy noticed about itself: see testlib.ps1)
}

# ---------------------------------------------------------------- the page
function Get-Figure([string]$Name, [string]$Caption) {
    if (Test-Path -LiteralPath (Join-Path $OutDir "$Name.png")) {
        "<figure><a href=""$Name.png""><img src=""$Name.png"" loading=""lazy"" alt=""$Caption""></a><figcaption>$Caption</figcaption></figure>"
    } else { "<figure class=""missing""><div>not rendered</div><figcaption>$Caption</figcaption></figure>" }
}
$css = @'
:root { color-scheme: dark; }
* { box-sizing: border-box; }
body { margin: 0; padding: 32px 40px 80px; background: #111315; color: #e6e8ea; font: 15px/1.5 "Segoe UI Variable Text", "Segoe UI", system-ui, sans-serif; }
h1 { font-size: 26px; font-weight: 600; margin: 0 0 6px; }
h2 { font-size: 19px; font-weight: 600; margin: 44px 0 4px; }
h3 { font-size: 15px; font-weight: 600; margin: 26px 0 8px; color: #c5cad0; }
p { margin: 4px 0 12px; max-width: 78ch; color: #b4bac1; }
code { font: 13px "Cascadia Mono", Consolas, monospace; background: #1c2024; border: 1px solid #2a3036; border-radius: 4px; padding: 1px 5px; color: #dfe3e7; }
table { border-collapse: collapse; margin: 14px 0 6px; }
th, td { text-align: left; padding: 7px 18px 7px 0; border-bottom: 1px solid #262b30; vertical-align: top; }
th { color: #9aa2ab; font-weight: 600; font-size: 13px; }
.pair { display: grid; grid-template-columns: 1fr 1fr; gap: 18px; }
.single { display: grid; grid-template-columns: minmax(0, 900px); }
.heads { position: sticky; top: 0; z-index: 2; background: #111315; padding: 10px 0 8px; border-bottom: 1px solid #262b30; font-weight: 600; }
figure { margin: 0; min-width: 0; }
figure img { display: block; width: 100%; height: auto; border: 1px solid #2a3036; border-radius: 6px; }
figcaption { font-size: 13px; color: #9aa2ab; margin-top: 6px; }
.missing div { border: 1px dashed #3a4148; border-radius: 6px; padding: 60px 0; text-align: center; color: #7b848d; }
@media (max-width: 900px) { .pair { grid-template-columns: 1fr; } body { padding: 20px; } }
'@
$tiers = @'
<table>
<tr><th>Tier</th><th>Used when</th><th>What draws</th><th>See it live</th></tr>
<tr><td>Standard</td><td>Windows can supply a memory bitmap and fonts</td>
<td>Own renderer for shapes, GDI ClearType for text, native edit control and menus</td><td><code>taskwarden.exe</code></td></tr>
<tr><td>Safe graphics</td><td>A GDI memory DC, bitmap or font cannot be created; or on request</td>
<td>Own renderer, built-in font, drawn icons, own text input and menus. No Win32 drawing objects</td>
<td><code>taskwarden.exe --safe-mode</code><br><code>taskwarden-test.exe --debug-fail gdi</code></td></tr>
<tr><td>Single fallbacks</td><td>Only the edit control, or only the menu, cannot be created</td>
<td>Standard graphics with just that part drawn by the app</td><td><code>taskwarden-test.exe --debug-fail edit,menu</code></td></tr>
<tr><td>Rescue console</td><td>No window can be created at all</td>
<td>A text-mode task manager in a console, inside the same process</td>
<td><code>taskwarden-test.exe --debug-fail window</code><br><code>tw.exe rescue-console</code></td></tr>
</table>
<p>If Task Warden is already running, add <code>--new-instance</code> to open a second copy instead of switching to the first.</p>
'@
function Get-Page([string]$ConsoleNote) {
    '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">'
    "<title>Task Warden: every graphics tier</title><style>$css</style></head><body>"
    '<h1>Task Warden: every graphics tier</h1>'
    "<p>Rendered on this machine on $(Get-Date -Format 'd MMMM yyyy, HH:mm') by <code>tools\dev\gallery.ps1</code>. The failures are simulated"
    'with the <code>--debug-fail</code> switch of the test program, so each picture comes from the real fallback code. Click a picture for full size.</p>'
    $tiers
    '<h2>Standard and safe graphics, page by page</h2><p>Left: standard graphics. Right: the same page after GDI was made to fail,'
    'which switches the whole window to safe graphics by itself.</p>'
    '<div class="pair heads"><div>Standard graphics</div><div>Safe graphics (automatic)</div></div>'
    foreach ($page in $pages) { "<h3>$($page.title)</h3><div class=""pair"">$(Get-Figure "std_$($page.id)" 'Standard')$(Get-Figure "safe_$($page.id)" 'Safe graphics')</div>" }
    '<h3>Typing a filter (Ctrl+F, then "svch")</h3><div class="pair">'
    Get-Figure 'std_typing' 'Standard: native edit control'
    Get-Figure 'safe_typing' 'Safe graphics: text input drawn and handled by the app'
    '</div><h3>Context menu on a process</h3><div class="pair">'
    '<figure class="missing"><div>The native menu is a separate window owned by Windows,<br>so it is not part of an offscreen render.</div>'
    '<figcaption>Standard: native menu</figcaption></figure>'
    Get-Figure 'safe_menu' 'Safe graphics: menu drawn by the app'
    '</div><h2>Single fallbacks</h2><p>Standard graphics stay in use; only the part Windows could not supply is replaced.</p><div class="pair">'
    Get-Figure 'only_edit' 'Edit control unavailable: own text input, with ClearType text'
    Get-Figure 'only_menu' 'Menu unavailable: own menu, with ClearType text'
    '</div><h2>Rescue console</h2><p>Window creation was made to fail. Task Warden went on as a task manager in a console, in the same process.</p><div class="single">'
    if ($ConsoleNote) { "<p>$ConsoleNote</p>" } else { Get-Figure 'console' 'The rescue console, captured after several refreshes' }
    '</div></body></html>'
}

# ---------------------------------------------------------------- all of it
$problems = New-Object System.Collections.ArrayList
$consoleNote = ''
try {
    Open-Suite -Name 'gallery'
    if (-not $OutDir) { $OutDir = Join-Path $script:RepositoryRoot 'build\gallery' }
    $OutDir = Resolve-NewPath $OutDir
    $null = New-Item -ItemType Directory -Force $OutDir
    $consolePicture = Join-Path $OutDir 'console.png'
    foreach ($shot in $shots) { $shot.file = Join-Path $OutDir "$($shot.name).png" }
    foreach ($file in @($shots | ForEach-Object { $_.file }) + $consolePicture) { Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue }

    Open-ProcessJob
    $started = New-Object System.Collections.ArrayList
    foreach ($shot in $shots) {
        Wait-Shots $started ($Parallel - 1)
        Start-Shot $shot $Size
        $null = $started.Add($shot)
    }
    Wait-Shots $started 0
    foreach ($shot in $shots) {
        $problem = Get-ShotProblem $shot
        if ($problem) { $null = $problems.Add("$($shot.name) ($problem)") }
    }

    # The console tier: its window is found through the console itself, so it can be no other.
    try {
        $console = Start-App @('--new-instance', '--no-recover', '--instance-name', "gallery$PID", '--debug-fail', 'window')
        Start-Sleep -Seconds 7   # several refreshes, so anything left over from an earlier frame would show
        if ($console.HasExited) { throw ('it ended with code 0x{0:X}' -f $console.ExitCode) }
        $windowFile = Join-Path $script:Suite.Profile 'console-window.txt'
        $screen = Read-Console $console '' 'gallery-console' $windowFile
        if ($screen -notmatch 'Task Warden rescue console') { throw 'its screen does not show the rescue console' }
        $consoleWindow = [IntPtr][int64][IO.File]::ReadAllText($windowFile)
        if ($consoleWindow -ne $NoWindow -and $Win::IsWindowVisible($consoleWindow)) { Save-WindowPicture $consoleWindow $consolePicture }
        else { $consoleNote = 'The rescue console came up, but as a tab of a terminal that shares its window with others, so no picture was taken.' }
        $null = Read-Console $console 'Q' 'gallery-console'
        if (-not $console.WaitForExit(5000)) { throw 'it did not end when asked to' }
    } catch {
        $consoleNote = "The rescue console failed: $($_.Exception.Message)."
        $null = $problems.Add("console ($($_.Exception.Message))")
    }

    $index = Join-Path $OutDir 'index.html'
    [IO.File]::WriteAllText($index, (@(Get-Page ([Net.WebUtility]::HtmlEncode($consoleNote))) -join "`n"), (New-Object System.Text.UTF8Encoding $false))
} finally { Close-Suite }

$made = @($shots | Where-Object { Test-Path -LiteralPath $_.file }).Count
"wrote $index ($made of $($shots.Count) pictures$(if (Test-Path -LiteralPath $consolePicture) { ' and the console' }))"
if ($consoleNote) { "console: $consoleNote" }
if ($problems.Count) { "FAILED: $($problems -join ', ')" }
if (-not $NoOpen) { Start-Process $index }
exit [int]($problems.Count -ne 0)
