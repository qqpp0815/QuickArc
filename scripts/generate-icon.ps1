$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$root = Split-Path $PSScriptRoot -Parent
$assetsDir = Join-Path $root "src\QuickArc.UI\Assets"
$shellIconsDir = Join-Path $root "src\ShellExt\Icons"
New-Item -ItemType Directory -Force -Path $assetsDir | Out-Null
New-Item -ItemType Directory -Force -Path $shellIconsDir | Out-Null

function New-RoundedRectPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2
    if ($d -le 0.1) {
        $path.AddRectangle((New-Object System.Drawing.RectangleF($x, $y, $w, $h)))
        return $path
    }
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

function Write-IcoFromFrames([string]$OutPath, $Frames) {
    $fs = [System.IO.File]::Create($OutPath)
    $bw = New-Object System.IO.BinaryWriter($fs)
    try {
        $bw.Write([uint16]0)
        $bw.Write([uint16]1)
        $bw.Write([uint16]$Frames.Count)
        $offset = 6 + (16 * $Frames.Count)
        foreach ($f in $Frames) {
            $sz = [int]$f[0]
            $png = [byte[]]$f[1]
            $dim = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
            $bw.Write($dim)
            $bw.Write($dim)
            $bw.Write([byte]0)
            $bw.Write([byte]0)
            $bw.Write([uint16]1)
            $bw.Write([uint16]32)
            $bw.Write([uint32]$png.Length)
            $bw.Write([uint32]$offset)
            $offset += $png.Length
        }
        foreach ($f in $Frames) {
            $bw.Write([byte[]]$f[1])
        }
    } finally {
        $bw.Dispose()
        $fs.Dispose()
    }
}

function Render-AppIconPng([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)

    $pad = $size * 0.06
    $w = $size - $pad * 2
    $radius = $size * 0.22

    $rectPath = New-RoundedRectPath $pad $pad $w $w $radius
    $bgBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.PointF(0, 0)),
        (New-Object System.Drawing.PointF($size, $size)),
        [System.Drawing.Color]::FromArgb(255, 37, 99, 235),
        [System.Drawing.Color]::FromArgb(255, 79, 70, 229))
    $g.FillPath($bgBrush, $rectPath)

    $hiPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(70, 255, 255, 255), [math]::Max(1.0, $size * 0.025))
    $g.DrawPath($hiPen, $rectPath)

    $boxW = $size * 0.56
    $boxH = $size * 0.48
    $boxX = ($size - $boxW) / 2
    $boxY = $size * 0.28
    $boxPath = New-RoundedRectPath $boxX $boxY $boxW $boxH ($size * 0.07)
    $boxBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(46, 255, 255, 255))
    $g.FillPath($boxBrush, $boxPath)
    $boxPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(220, 255, 255, 255), [math]::Max(1.0, $size * 0.045))
    $g.DrawPath($boxPen, $boxPath)

    $flapY = $boxY + $boxH * 0.30
    $g.DrawLine($boxPen, $boxX + $size * 0.01, $flapY, $boxX + $boxW - $size * 0.01, $flapY)

    $bolt = [System.Drawing.PointF[]]@(
        (New-Object System.Drawing.PointF(($size * 0.54), ($size * 0.16))),
        (New-Object System.Drawing.PointF(($size * 0.37), ($size * 0.52))),
        (New-Object System.Drawing.PointF(($size * 0.50), ($size * 0.52))),
        (New-Object System.Drawing.PointF(($size * 0.44), ($size * 0.84))),
        (New-Object System.Drawing.PointF(($size * 0.65), ($size * 0.46))),
        (New-Object System.Drawing.PointF(($size * 0.51), ($size * 0.46)))
    )
    $boltBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
    $g.FillPolygon($boltBrush, $bolt)

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()
    $ms.Dispose(); $boltBrush.Dispose(); $boxPen.Dispose(); $boxBrush.Dispose(); $boxPath.Dispose()
    $hiPen.Dispose(); $bgBrush.Dispose(); $rectPath.Dispose(); $g.Dispose(); $bmp.Dispose()
    return $bytes
}

function Render-ArchiveIconPng([int]$size, [string]$label, [int]$r1, [int]$g1, [int]$b1, [int]$r2, [int]$g2, [int]$b2) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $g.Clear([System.Drawing.Color]::Transparent)

    # Document sheet coordinates with folded top-right corner
    $x = $size * 0.14
    $y = $size * 0.06
    $w = $size * 0.72
    $h = $size * 0.88
    $fold = $size * 0.21
    $cr = $size * 0.08

    # Subtle drop shadow
    if ($size -ge 32) {
        $shPath = New-RoundedRectPath ($x + $size * 0.015) ($y + $size * 0.03) $w $h $cr
        $shBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(35, 15, 23, 42))
        $g.FillPath($shBrush, $shPath)
        $shBrush.Dispose(); $shPath.Dispose()
    }

    # Main page polygon (white/cool-slate)
    $page = New-Object System.Drawing.Drawing2D.GraphicsPath
    $page.StartFigure()
    $page.AddArc($x, $y, $cr * 2, $cr * 2, 180, 90)
    $page.AddLine($x + $cr, $y, $x + $w - $fold, $y)
    $page.AddLine($x + $w - $fold, $y, $x + $w, $y + $fold)
    $page.AddLine($x + $w, $y + $fold, $x + $w, $y + $h - $cr)
    $page.AddArc($x + $w - $cr * 2, $y + $h - $cr * 2, $cr * 2, $cr * 2, 0, 90)
    $page.AddLine($x + $w - $cr, $y + $h, $x + $cr, $y + $h)
    $page.AddArc($x, $y + $h - $cr * 2, $cr * 2, $cr * 2, 90, 90)
    $page.CloseFigure()

    $pageBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.PointF(0, $y)),
        (New-Object System.Drawing.PointF(0, ($y + $h))),
        [System.Drawing.Color]::FromArgb(255, 255, 255, 255),
        [System.Drawing.Color]::FromArgb(255, 238, 242, 247))
    $g.FillPath($pageBrush, $page)

    $borderPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 203, 213, 225), [math]::Max(1.0, $size * 0.032))
    $g.DrawPath($borderPen, $page)

    # Folded corner triangle
    $corner = [System.Drawing.PointF[]]@(
        (New-Object System.Drawing.PointF(($x + $w - $fold), $y)),
        (New-Object System.Drawing.PointF(($x + $w - $fold), ($y + $fold))),
        (New-Object System.Drawing.PointF(($x + $w), ($y + $fold)))
    )
    $cornerBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 226, 232, 240))
    $g.FillPolygon($cornerBrush, $corner)
    $g.DrawPolygon($borderPen, $corner)

    # Vertical zipper accent stripe down upper-left center
    $zipX = $x + $w * 0.30
    $zipW = [math]::Max(2.0, $size * 0.085)
    $zipBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(220, $r1, $g1, $b1))
    $zipDarkBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(145, $r2, $g2, $b2))
    $toothH = [math]::Max(2.0, $size * 0.055)
    $toothTop = $y + $size * 0.06
    $toothLimit = $y + $h * 0.49
    $i = 0
    while ($toothTop + $toothH -le $toothLimit) {
        if ($i % 2 -eq 0) {
            $g.FillRectangle($zipBrush, $zipX, $toothTop, $zipW * 0.55, $toothH * 0.72)
        } else {
            $g.FillRectangle($zipDarkBrush, $zipX + $zipW * 0.45, $toothTop, $zipW * 0.55, $toothH * 0.72)
        }
        $toothTop += $toothH
        $i++
    }
    # Zipper slider pull
    $pullY = $toothLimit + $size * 0.005
    $pullPath = New-RoundedRectPath ($zipX - $zipW * 0.12) $pullY ($zipW * 1.24) ($size * 0.085) ($size * 0.025)
    $g.FillPath($zipBrush, $pullPath)

    # Bold color-coded bottom extension badge
    $badgeX = $x - $size * 0.04
    $badgeW = $w + $size * 0.08
    $badgeH = $size * 0.31
    $badgeY = $y + $h - $badgeH - $size * 0.08
    $badgePath = New-RoundedRectPath $badgeX $badgeY $badgeW $badgeH ($size * 0.075)
    $badgeBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.PointF($badgeX, $badgeY)),
        (New-Object System.Drawing.PointF(($badgeX + $badgeW), ($badgeY + $badgeH))),
        [System.Drawing.Color]::FromArgb(255, $r1, $g1, $b1),
        [System.Drawing.Color]::FromArgb(255, $r2, $g2, $b2))
    $g.FillPath($badgeBrush, $badgePath)

    # Crisp centered extension label
    if ($size -ge 24) {
        $fontFactor = if ($label.Length -le 2) { 0.21 } else { 0.18 }
        $fontSize = [math]::Max(6.0, $size * $fontFactor)
        $font = New-Object System.Drawing.Font("Segoe UI", $fontSize, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
        $sf = New-Object System.Drawing.StringFormat
        $sf.Alignment = [System.Drawing.StringAlignment]::Center
        $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
        $textBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
        $rect = New-Object System.Drawing.RectangleF($badgeX, ($badgeY + $size * 0.008), $badgeW, $badgeH)
        $g.DrawString($label, $font, $textBrush, $rect, $sf)
        $textBrush.Dispose(); $sf.Dispose(); $font.Dispose()
    } else {
        # For tiny 16x16 icons, draw crisp clean white horizontal bar inside colored badge
        $barBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(220, 255, 255, 255))
        $g.FillRectangle($barBrush, $badgeX + $badgeW * 0.22, $badgeY + $badgeH * 0.36, $badgeW * 0.56, [math]::Max(1.5, $badgeH * 0.28))
        $barBrush.Dispose()
    }

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()
    $ms.Dispose(); $badgeBrush.Dispose(); $badgePath.Dispose(); $pullPath.Dispose()
    $zipDarkBrush.Dispose(); $zipBrush.Dispose(); $cornerBrush.Dispose(); $borderPen.Dispose()
    $pageBrush.Dispose(); $page.Dispose(); $g.Dispose(); $bmp.Dispose()
    return $bytes
}

$sizes = @(16, 24, 32, 48, 64, 256)

# 1. App Icon
$appFrames = @()
foreach ($s in $sizes) { $appFrames += ,@($s, (Render-AppIconPng $s)) }
$appOut = Join-Path $assetsDir "QuickArc.ico"
Write-IcoFromFrames $appOut $appFrames
Write-Output "Generated app icon: $appOut ($([math]::Round((Get-Item $appOut).Length / 1KB, 1)) KB)"

# 2. 6 Color-Coded Archive Format Icons (embedded into QuickArcShellExt.dll as IDs 101..106)
$arcSpecs = @(
    @{ Name="arc_zip.ico"; Label="ZIP"; R1=37;  G1=99;  B1=235; R2=29;  G2=78;  B2=216 },
    @{ Name="arc_7z.ico";  Label="7Z";  R1=124; G1=58;  B1=237; R2=91;  G2=33;  B2=182 },
    @{ Name="arc_rar.ico"; Label="RAR"; R1=217; G1=119; B1=6;   R2=180; G2=83;  B2=9   },
    @{ Name="arc_zst.ico"; Label="ZST"; R1=5;   G1=150; B1=105; R2=4;   G2=120; B2=87  },
    @{ Name="arc_tar.ico"; Label="TAR"; R1=13;  G1=148; B1=136; R2=15;  G2=118; B2=110 },
    @{ Name="arc_iso.ico"; Label="ISO"; R1=71;  G1=85;  B1=105; R2=51;  G2=65;  B2=85  }
)
foreach ($spec in $arcSpecs) {
    $frames = @()
    foreach ($s in $sizes) {
        $frames += ,@($s, (Render-ArchiveIconPng $s $spec.Label $spec.R1 $spec.G1 $spec.B1 $spec.R2 $spec.G2 $spec.B2))
    }
    $out = Join-Path $shellIconsDir $spec.Name
    Write-IcoFromFrames $out $frames
    Write-Output "Generated archive icon: $out ($([math]::Round((Get-Item $out).Length / 1KB, 1)) KB)"
}

# 3. MSIX Sparse Package Logo Assets (for Win11 first-level right-click menu)
$msixAssetsDir = Join-Path $root "packaging\SparsePackage\Assets"
New-Item -ItemType Directory -Force -Path $msixAssetsDir | Out-Null
foreach ($logo in @(
    @{ Name="StoreLogo.png"; Size=50 },
    @{ Name="Square44x44Logo.png"; Size=44 },
    @{ Name="Square150x150Logo.png"; Size=150 }
)) {
    $pngBytes = Render-AppIconPng $logo.Size
    $dst = Join-Path $msixAssetsDir $logo.Name
    [System.IO.File]::WriteAllBytes($dst, $pngBytes)
    Write-Output "Generated MSIX asset: $dst ($($logo.Size)x$($logo.Size))"
}
