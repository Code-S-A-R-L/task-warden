# Generates res\taskwarden.ico (several sizes; the small ones as bitmaps, the 256 pixel one PNG-compressed) with GDI+.
# Run once; the .ico is checked in next to the .rc file.
#   tools\gen\make-icon.ps1                          writes the icon
#   tools\gen\make-icon.ps1 -Preview build\icon.png  also writes the 256 pixel picture, to look at
# The icon is replaced only once the new one is complete: a run that fails leaves it as it is.
#Requires -Version 5.1
#Requires -PSEdition Desktop
param([string]$Out = '', [string]$Preview = '')
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'tests\testlib.ps1')   # (for where the repository is)
Add-Type -AssemblyName System.Drawing

if (-not $Out) { $Out = Join-Path $script:RepositoryRoot 'res\taskwarden.ico' }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)

function New-IconBitmap([int]$Size) {
    $scale = $Size / 256.0
    $pad = 12 * $scale
    $side = $Size - 2 * $pad
    $corner = 2 * 58 * $scale   # diameter of the rounded corners
    $used = New-Object System.Collections.ArrayList
    $bitmap = New-Object System.Drawing.Bitmap $Size, $Size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    try {
        $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
        $null = $used.Add($graphics)
        $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $graphics.Clear([System.Drawing.Color]::Transparent)

        # Rounded square body
        $body = New-Object System.Drawing.Drawing2D.GraphicsPath
        $null = $used.Add($body)
        $far = $pad + $side - $corner
        $body.AddArc($pad, $pad, $corner, $corner, 180, 90)
        $body.AddArc($far, $pad, $corner, $corner, 270, 90)
        $body.AddArc($far, $far, $corner, $corner, 0, 90)
        $body.AddArc($pad, $far, $corner, $corner, 90, 90)
        $body.CloseFigure()
        $box = New-Object System.Drawing.RectangleF $pad, $pad, $side, $side
        $from = [System.Drawing.Color]::FromArgb(255, 0x3d, 0x9a, 0xf5); $to = [System.Drawing.Color]::FromArgb(255, 0x1a, 0x4f, 0xc4)
        $blue = New-Object System.Drawing.Drawing2D.LinearGradientBrush $box, $from, $to, 55.0
        $null = $used.Add($blue)
        $graphics.FillPath($blue, $body)

        # Soft top highlight
        $from = [System.Drawing.Color]::FromArgb(46, 255, 255, 255); $to = [System.Drawing.Color]::FromArgb(0, 255, 255, 255)
        $light = New-Object System.Drawing.Drawing2D.LinearGradientBrush $box, $from, $to, 90.0
        $null = $used.Add($light)
        $graphics.FillPath($light, $body)

        # Activity pulse
        $points = @(@(40, 138), @(88, 138), @(110, 84), @(138, 186), @(162, 112), @(176, 138), @(216, 138)) |
            ForEach-Object { New-Object System.Drawing.PointF ($_[0] * $scale), ($_[1] * $scale) }
        $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::White), ([single][Math]::Max(1.6, 17 * $scale))
        $null = $used.Add($pen)
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        $graphics.DrawLines($pen, [System.Drawing.PointF[]]$points)
        return $bitmap
    } catch {
        $bitmap.Dispose()
        throw
    } finally { foreach ($item in $used) { $item.Dispose() } }
}

# Small sizes are stored as plain bitmaps: Windows can load those without starting its imaging
# component, which matters because the window icon is loaded on the startup path. Only the 256 pixel
# one (used by Explorer's large views) is PNG-compressed.
function Get-IconDib($Bitmap) {
    $width = $Bitmap.Width; $height = $Bitmap.Height
    $memory = New-Object System.IO.MemoryStream
    $writer = New-Object System.IO.BinaryWriter $memory
    # A BITMAPINFOHEADER; the height counts the colour rows and the rows of the mask.
    $writer.Write([UInt32]40); $writer.Write([Int32]$width); $writer.Write([Int32]($height * 2)); $writer.Write([UInt16]1); $writer.Write([UInt16]32)
    $writer.Write([UInt32]0); $writer.Write([UInt32]($width * $height * 4)); $writer.Write([Int32]0); $writer.Write([Int32]0); $writer.Write([UInt32]0); $writer.Write([UInt32]0)
    $all = New-Object System.Drawing.Rectangle 0, 0, $width, $height
    $data = $Bitmap.LockBits($all, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    try {
        $row = New-Object byte[] ($width * 4)
        for ($y = $height - 1; $y -ge 0; $y--) {   # bottom-up
            [System.Runtime.InteropServices.Marshal]::Copy([IntPtr]($data.Scan0.ToInt64() + $y * $data.Stride), $row, 0, $row.Length)
            $writer.Write($row)
        }
    } finally { $Bitmap.UnlockBits($data) }
    $mask = New-Object byte[] ([int]([math]::Floor(($width + 31) / 32)) * 4 * $height)   # AND mask: unused, the alpha channel decides
    $writer.Write($mask)
    $writer.Flush()
    return , $memory.ToArray()
}

$images = New-Object System.Collections.ArrayList   # each: size, bytes
foreach ($size in 16, 20, 24, 32, 40, 48, 64, 256) {
    $bitmap = New-IconBitmap $size
    try {
        if ($size -ge 256) {
            $png = New-Object System.IO.MemoryStream
            $bitmap.Save($png, [System.Drawing.Imaging.ImageFormat]::Png)
            [byte[]]$bytes = $png.ToArray()
            if ($Preview) { [IO.File]::WriteAllBytes($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Preview), $bytes) }
        } else { [byte[]]$bytes = Get-IconDib $bitmap }
        $null = $images.Add(@{ size = $size; bytes = $bytes })
    } finally { $bitmap.Dispose() }
}

$folder = Split-Path -Parent $Out
$null = New-Item -ItemType Directory -Force $folder
$fresh = "$Out.new"
try {
    $writer = New-Object System.IO.BinaryWriter ([System.IO.File]::Create($fresh))
    try {
        $writer.Write([UInt16]0); $writer.Write([UInt16]1); $writer.Write([UInt16]$images.Count)
        $offset = 6 + 16 * $images.Count
        foreach ($image in $images) {
            $edge = if ($image.size -ge 256) { 0 } else { $image.size }   # (0 stands for 256)
            $writer.Write([Byte]$edge); $writer.Write([Byte]$edge); $writer.Write([Byte]0); $writer.Write([Byte]0)
            $writer.Write([UInt16]1); $writer.Write([UInt16]32)
            $writer.Write([UInt32]$image.bytes.Length); $writer.Write([UInt32]$offset)
            $offset += $image.bytes.Length
        }
        foreach ($image in $images) { $writer.Write([Byte[]]$image.bytes) }
    } finally { $writer.Dispose() }
    Move-Item -LiteralPath $fresh -Destination $Out -Force
} finally { if (Test-Path -LiteralPath $fresh) { Remove-Item -LiteralPath $fresh -Force } }
"wrote $Out"
