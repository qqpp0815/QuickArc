$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$root = Split-Path $PSScriptRoot -Parent
$assetsDir = Join-Path $root "src\QuickArc.UI\Assets"
New-Item -ItemType Directory -Force -Path $assetsDir | Out-Null
$outPath = Join-Path $assetsDir "QuickArc.ico"

function New-RoundedRectPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

function Render-IconPng([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)

    $pad = $size * 0.06
    $w = $size - $pad * 2
    $radius = $size * 0.22

    # Background squircle gradient (#2563EB -> #4F46E5)
    $rectPath = New-RoundedRectPath $pad $pad $w $w $radius
    $p1 = New-Object System.Drawing.PointF(0, 0)
    $p2 = New-Object System.Drawing.PointF($size, $size)
    $c1 = [System.Drawing.Color]::FromArgb(255, 37, 99, 235)
    $c2 = [System.Drawing.Color]::FromArgb(255, 79, 70, 229)
    $bgBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush($p1, $p2, $c1, $c2)
    $g.FillPath($bgBrush, $rectPath)

    # Subtle top highlight border
    $hiPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(70, 255, 255, 255), [math]::Max(1.0, $size * 0.025))
    $g.DrawPath($hiPen, $rectPath)

    # Geometric archive box band (left/center translucent white)
    $boxW = $size * 0.56
    $boxH = $size * 0.48
    $boxX = ($size - $boxW) / 2
    $boxY = $size * 0.28
    $boxPath = New-RoundedRectPath $boxX $boxY $boxW $boxH ($size * 0.07)
    $boxBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(46, 255, 255, 255))
    $g.FillPath($boxBrush, $boxPath)
    $boxPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(220, 255, 255, 255), [math]::Max(1.0, $size * 0.045))
    $g.DrawPath($boxPen, $boxPath)

    # Top archive flap line
    $flapY = $boxY + $boxH * 0.30
    $g.DrawLine($boxPen, $boxX + $size * 0.01, $flapY, $boxX + $boxW - $size * 0.01, $flapY)

    # Crisp white + cyan lightning accent (symbolizing "Quick")
    $bolt = [System.Drawing.PointF[]]@(
        (New-Object System.Drawing.PointF(($size * 0.54), ($size * 0.16))),
        (New-Object System.Drawing.PointF(($size * 0.37), ($size * 0.52))),
        (New-Object System.Drawing.PointF(($size * 0.50), ($size * 0.52))),
        (New-Object System.Drawing.PointF(($size * 0.44), ($size * 0.84))),
        (New-Object System.Drawing.PointF(($size * 0.65), ($size * 0.46))),
        (New-Object System.Drawing.PointF(($size * 0.51), ($size * 0.46)))
    )
    $boltBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 255, 255, 255))
    $g.FillPolygon($boltBrush, $bolt)

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()

    $ms.Dispose()
    $boltBrush.Dispose()
    $boxPen.Dispose()
    $boxBrush.Dispose()
    $boxPath.Dispose()
    $hiPen.Dispose()
    $bgBrush.Dispose()
    $rectPath.Dispose()
    $g.Dispose()
    $bmp.Dispose()
    return $bytes
}

$sizes = @(16, 24, 32, 48, 64, 256)
$frames = @()
foreach ($s in $sizes) {
    $frames += ,@($s, (Render-IconPng $s))
}

# Write standard ICO container holding PNG frames (supported natively by Windows Vista+/WPF/Explorer)
$fs = [System.IO.File]::Create($outPath)
$bw = New-Object System.IO.BinaryWriter($fs)
try {
    # ICONDIR header (6 bytes)
    $bw.Write([uint16]0)               # reserved
    $bw.Write([uint16]1)               # type = icon
    $bw.Write([uint16]$frames.Count)   # count

    $offset = 6 + (16 * $frames.Count)
    foreach ($f in $frames) {
        $sz = [int]$f[0]
        $png = [byte[]]$f[1]
        $dim = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
        $bw.Write($dim)                # width
        $bw.Write($dim)                # height
        $bw.Write([byte]0)             # color palette
        $bw.Write([byte]0)             # reserved
        $bw.Write([uint16]1)           # color planes
        $bw.Write([uint16]32)          # bits per pixel
        $bw.Write([uint32]$png.Length) # bytes in res
        $bw.Write([uint32]$offset)     # image offset
        $offset += $png.Length
    }
    foreach ($f in $frames) {
        $bw.Write([byte[]]$f[1])
    }
} finally {
    $bw.Dispose()
    $fs.Dispose()
}

Write-Output "Generated icon: $outPath ($([math]::Round((Get-Item $outPath).Length / 1KB, 1)) KB)"
