# Draws the application icon. Run it only to change the design, and commit the results.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path $PSScriptRoot -Parent
$assets = Join-Path $root 'packaging\Assets'
New-Item -ItemType Directory -Force $assets | Out-Null

function New-Rounded([float]$X, [float]$Y, [float]$W, [float]$H, [float]$R) {
    $path = New-Object Drawing.Drawing2D.GraphicsPath
    $d = 2 * $R
    $path.AddArc($X, $Y, $d, $d, 180, 90)
    $path.AddArc($X + $W - $d, $Y, $d, $d, 270, 90)
    $path.AddArc($X + $W - $d, $Y + $H - $d, $d, $d, 0, 90)
    $path.AddArc($X, $Y + $H - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    $path
}
function New-Brush([int]$R, [int]$G, [int]$B) { New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb($R, $G, $B)) }

# Two stacked photos on a 100 x 100 grid. $Part is the share of the image that the icon fills.
function New-Picture([int]$Size, [float]$Part) {
    $large = 8 * [math]::Min($Size, 128)
    $image = New-Object Drawing.Bitmap $large, $large
    $g = [Drawing.Graphics]::FromImage($image)
    $g.SmoothingMode = 'AntiAlias'
    $scale = $large * $Part / 100
    $g.TranslateTransform($large * (1 - $Part) / 2, $large * (1 - $Part) / 2)
    $g.ScaleTransform($scale, $scale)
    $g.FillPath((New-Brush 96 165 230), (New-Rounded 20 8 76 66 9))
    $g.FillPath((New-Brush 255 255 255), (New-Rounded 2 22 82 72 11)) # keeps the two photos apart
    $front = New-Rounded 5 25 76 66 9
    $g.FillPath((New-Brush 0 95 184), $front)
    $g.FillEllipse((New-Brush 255 205 70), 17, 36, 16, 16)
    $g.SetClip($front)
    $g.FillPolygon((New-Brush 190 222 250), [Drawing.PointF[]]@((New-Object Drawing.PointF 28, 91), (New-Object Drawing.PointF 57, 46), (New-Object Drawing.PointF 86, 91)))
    $g.FillPolygon((New-Brush 255 255 255), [Drawing.PointF[]]@((New-Object Drawing.PointF 0, 93), (New-Object Drawing.PointF 27, 62), (New-Object Drawing.PointF 54, 93)))
    $g.Dispose()
    $result = New-Object Drawing.Bitmap $Size, $Size
    $g = [Drawing.Graphics]::FromImage($result)
    $g.InterpolationMode = 'HighQualityBicubic'
    $g.PixelOffsetMode = 'HighQuality'
    $g.DrawImage($image, (New-Object Drawing.Rectangle 0, 0, $Size, $Size))
    $g.Dispose()
    $image.Dispose()
    $stream = New-Object IO.MemoryStream
    $result.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
    $result.Dispose()
    , $stream.ToArray()
}

foreach ($scale in 100, 150, 200, 400) {
    foreach ($logo in @('Square44x44Logo', 44, 0.9), @('Square150x150Logo', 150, 0.5), @('StoreLogo', 50, 0.9)) {
        [IO.File]::WriteAllBytes((Join-Path $assets "$($logo[0]).scale-$scale.png"), (New-Picture ([int][math]::Round($logo[1] * $scale / 100)) $logo[2]))
    }
}
foreach ($size in 16, 20, 24, 32, 40, 48, 64, 256) { # taskbar and Start menu, without a colored plate behind
    $picture = New-Picture $size 1
    foreach ($form in '', '_altform-unplated', '_altform-lightunplated') { [IO.File]::WriteAllBytes((Join-Path $assets "Square44x44Logo.targetsize-$size$form.png"), $picture) }
}

$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$pictures = foreach ($size in $sizes) { , (New-Picture $size 1) }
$stream = New-Object IO.MemoryStream
$writer = New-Object IO.BinaryWriter $stream
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $writer.Write([byte]($sizes[$i] % 256)); $writer.Write([byte]($sizes[$i] % 256)); $writer.Write([uint16]0)
    $writer.Write([uint16]1); $writer.Write([uint16]32); $writer.Write([uint32]$pictures[$i].Length); $writer.Write([uint32]$offset)
    $offset += $pictures[$i].Length
}
foreach ($picture in $pictures) { $writer.Write([byte[]]$picture) }
[IO.File]::WriteAllBytes((Join-Path $root 'src\ui\app.ico'), $stream.ToArray())
