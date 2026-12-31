# Tiles several screenshots into one contact sheet (for a quick visual check of many pages at once).
#   tools\dev\sheet.ps1 -Out sheet.png -Images a.png,b.png,c.png,d.png [-Columns 2] [-Scale 0.5]
# Every tile has the size of the first picture, scaled. A picture that is not there is an error: a
# sheet with a tile missing would look like a complete one.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string[]]$Images,
    [ValidateRange(1, 64)][int]$Columns = 2,
    [ValidateRange(0.01, 10)][double]$Scale = 0.5
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# (.NET takes a relative name to mean the folder the process was started in, not this shell's location.)
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$missing = @($Images | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
if ($missing.Count) { throw "not found: $($missing -join ', ')" }

$loaded = New-Object System.Collections.ArrayList
$sheet = $null
$graphics = $null
try {
    foreach ($image in $Images) { $null = $loaded.Add([System.Drawing.Image]::FromFile((Resolve-Path -LiteralPath $image).ProviderPath)) }
    $tileWidth = [math]::Max(1, [int]($loaded[0].Width * $Scale))
    $tileHeight = [math]::Max(1, [int]($loaded[0].Height * $Scale))
    $rows = [int][math]::Ceiling($loaded.Count / $Columns)
    $sheet = New-Object System.Drawing.Bitmap ($tileWidth * $Columns), ($tileHeight * $rows)
    $graphics = [System.Drawing.Graphics]::FromImage($sheet)
    $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $graphics.Clear([System.Drawing.Color]::Black)
    for ($i = 0; $i -lt $loaded.Count; $i++) {
        $graphics.DrawImage($loaded[$i], ($i % $Columns) * $tileWidth, [int][math]::Floor($i / $Columns) * $tileHeight, $tileWidth, $tileHeight)
    }
    $sheet.Save($target, [System.Drawing.Imaging.ImageFormat]::Png)
} finally {
    if ($graphics) { $graphics.Dispose() }
    if ($sheet) { $sheet.Dispose() }
    foreach ($picture in $loaded) { $picture.Dispose() }
}
"wrote $target ($($loaded.Count) images)"
