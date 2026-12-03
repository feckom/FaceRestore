# Draws src\app.ico: a face, pixelated on the left (degraded) and sharp on the right (restored).
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot

function Color($hex) { [Drawing.ColorTranslator]::FromHtml($hex) }
function Brush($hex) { New-Object Drawing.SolidBrush (Color $hex) }

function New-Canvas($size) {
    $bmp = New-Object Drawing.Bitmap $size, $size
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.PixelOffsetMode = 'HighQuality'
    return $bmp, $g
}

# Face in 256x256 coordinates.
function Draw-Face($g) {
    $g.FillEllipse((Brush '#F4C7A1'), 60, 44, 136, 176)
    $g.FillPie((Brush '#5A3426'), 52, 30, 152, 120, 180, 180)
    foreach ($x in 91, 143) { $g.FillEllipse((Brush '#1D2B4F'), $x, 112, 22, 24) }
    $g.FillEllipse((Brush '#DDA27E'), 119, 144, 18, 22)
    $pen = New-Object Drawing.Pen (Color '#B23A48'), 11
    $pen.StartCap = 'Round'; $pen.EndCap = 'Round'
    $g.DrawArc($pen, 94, 142, 68, 48, 25, 130)
}

function Draw-Master {
    $bmp, $g = New-Canvas 256
    # Rounded blue tile.
    $path = New-Object Drawing.Drawing2D.GraphicsPath
    foreach ($c in @(@(8, 8, 180), @(152, 8, 270), @(152, 152, 0), @(8, 152, 90))) {
        $path.AddArc($c[0], $c[1], 96, 96, $c[2], 90)
    }
    $path.CloseFigure()
    $grad = New-Object Drawing.Drawing2D.LinearGradientBrush (New-Object Drawing.Point 0, 0), (New-Object Drawing.Point 256, 256), (Color '#2F80ED'), (Color '#1B2A6B')
    $g.FillPath($grad, $path)

    $face, $fg = New-Canvas 256
    Draw-Face $fg
    # Mosaic version: shrink, then enlarge without smoothing.
    $tiny, $tg = New-Canvas 12
    $tg.InterpolationMode = 'HighQualityBilinear'
    $tg.DrawImage($face, 0, 0, 12, 12)

    $g.SetClip((New-Object Drawing.Rectangle 128, 0, 128, 256))
    $g.DrawImage($face, 0, 0, 256, 256)
    $g.SetClip((New-Object Drawing.Rectangle 0, 0, 128, 256))
    $g.InterpolationMode = 'NearestNeighbor'
    $g.SmoothingMode = 'None'
    $g.DrawImage($tiny, 0, 0, 256, 256)
    $g.ResetClip()
    $g.SmoothingMode = 'AntiAlias'

    $g.FillRectangle((Brush '#FFFFFF'), 125, 24, 6, 208)
    # Sparkle: the restored result.
    $star = [Drawing.PointF[]]@(
        (New-Object Drawing.PointF 204, 22), (New-Object Drawing.PointF 214, 50), (New-Object Drawing.PointF 242, 60),
        (New-Object Drawing.PointF 214, 70), (New-Object Drawing.PointF 204, 98), (New-Object Drawing.PointF 194, 70),
        (New-Object Drawing.PointF 166, 60), (New-Object Drawing.PointF 194, 50))
    $g.FillPolygon((Brush '#FFD54A'), $star)
    $g.Dispose(); $fg.Dispose(); $tg.Dispose(); $face.Dispose(); $tiny.Dispose()
    return $bmp
}

$master = Draw-Master
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$images = foreach ($s in $sizes) {
    $bmp, $g = New-Canvas $s
    $g.InterpolationMode = 'HighQualityBicubic'
    $g.DrawImage($master, 0, 0, $s, $s)
    $ms = New-Object IO.MemoryStream
    if ($s -eq 256) {
        $bmp.Save($ms, [Drawing.Imaging.ImageFormat]::Png)
    } else {
        # Classic 32-bit DIB entry: header, bottom-up BGRA, empty AND mask.
        $w = New-Object IO.BinaryWriter $ms
        $w.Write([int]40); $w.Write([int]$s); $w.Write([int](2 * $s)); $w.Write([int16]1); $w.Write([int16]32)
        foreach ($i in 1..6) { $w.Write([int]0) }
        for ($y = $s - 1; $y -ge 0; $y--) {
            for ($x = 0; $x -lt $s; $x++) { $w.Write([int]$bmp.GetPixel($x, $y).ToArgb()) }
        }
        $w.Write((New-Object byte[] ([Math]::Floor(($s + 31) / 32) * 4 * $s)))
        $w.Flush()
    }
    $g.Dispose(); $bmp.Dispose()
    , $ms.ToArray()
}

$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $out
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dim = [byte]($sizes[$i] % 256)
    $w.Write($dim); $w.Write($dim); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([int16]1); $w.Write([int16]32); $w.Write([int]$images[$i].Length); $w.Write([int]$offset)
    $offset += $images[$i].Length
}
foreach ($img in $images) { $w.Write([byte[]]$img) }
$w.Flush()
[IO.File]::WriteAllBytes("$root\src\app.ico", $out.ToArray())
if ($args[0]) { $master.Save($args[0]) }
$master.Dispose()
