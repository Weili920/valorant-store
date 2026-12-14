# Draws res\app.ico: a white shopping bag on a red rounded square (the app's accent color),
# as PNG images from 16 to 256 px. Rerun after changing the design, then rebuild.
#   powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1
# ASCII-only on purpose: PowerShell 5.1 reads a BOM-less .ps1 as the ANSI codepage.
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$pngs = New-Object 'System.Collections.Generic.List[byte[]]'

# A rounded rectangle from (x, y), w x h, corner radius r.
function RoundRect($x, $y, $w, $h, $r) {
    $d = 2 * $r
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc($x, $y, $d, $d, 180, 90)
    $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure()
    return $p
}

foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $u = [single]$s   # every length below is a fraction of the icon

    # Red rounded square with a small margin, corner radius 22%.
    $red = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 255, 70, 85))
    $g.FillPath($red, (RoundRect (0.04 * $u) (0.04 * $u) (0.92 * $u) (0.92 * $u) (0.22 * $u)))

    # The bag: a rounded body, and a handle that is a half ring running down into it.
    $white = [System.Drawing.Color]::FromArgb(255, 245, 246, 248)
    $g.FillPath((New-Object System.Drawing.SolidBrush $white), (RoundRect (0.26 * $u) (0.38 * $u) (0.48 * $u) (0.42 * $u) (0.06 * $u)))
    # One path, so the arc and the straight ends join without a seam.
    $w = 0.055 * $u
    $pen = New-Object System.Drawing.Pen $white, ([single]$w)
    $left = [single](0.37 * $u + $w / 2); $right = [single](0.63 * $u - $w / 2)
    $mid = [single](0.36 * $u); $top = [single](0.20 * $u + $w / 2); $low = [single](0.44 * $u)
    $handle = New-Object System.Drawing.Drawing2D.GraphicsPath
    $handle.AddLine($left, $low, $left, $mid)
    $handle.AddArc($left, $top, $right - $left, 2 * ($mid - $top), 180, 180)
    $handle.AddLine($right, $mid, $right, $low)
    $g.DrawPath($pen, $handle)

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $pngs.Add($ms.ToArray())
}

# ICO: header, one 16-byte entry per image, then the PNG data.
$out = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $out
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $px = [byte]($sizes[$i] % 256)   # 256 is written as 0
    $bw.Write($px); $bw.Write($px); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write($p) }
$bw.Flush()
$ico = Join-Path $root "res\app.ico"
[System.IO.File]::WriteAllBytes($ico, $out.ToArray())
Write-Host "Wrote $ico ($([math]::Round($out.Length / 1KB)) KB)"
