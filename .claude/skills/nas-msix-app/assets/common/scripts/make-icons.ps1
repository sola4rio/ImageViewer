# Creates every icon of the package, and an .ico for the program, from one square picture (512 x 512 or larger, transparent background).
# Run it only to change the design, and commit the results. ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
param([Parameter(Mandatory)][string]$Source, [string]$Ico)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$assets = Join-Path (Split-Path $PSScriptRoot -Parent) 'packaging\Assets'
New-Item -ItemType Directory -Force $assets | Out-Null
$picture = New-Object Drawing.Bitmap (Get-Item -LiteralPath $Source).FullName
if ($picture.Width -ne $picture.Height -or $picture.Width -lt 256) { throw "The picture must be square and at least 256 pixels: $($picture.Width) x $($picture.Height)" }

# $Part is the share of the image that the icon fills.
function New-Picture([int]$Size, [float]$Part) {
    $now = $picture
    $target = [int][math]::Max(1, [math]::Round($Size * $Part))
    while ($now.Width -ge 4 * $target) { # halve first: one large step loses thin lines
        $half = New-Object Drawing.Bitmap $now, (New-Object Drawing.Size ([int]($now.Width / 2)), ([int]($now.Width / 2)))
        if ($now -ne $picture) { $now.Dispose() }
        $now = $half
    }
    $result = New-Object Drawing.Bitmap $Size, $Size
    $g = [Drawing.Graphics]::FromImage($result)
    $g.InterpolationMode = 'HighQualityBicubic'
    $g.PixelOffsetMode = 'HighQuality'
    $at = [int](($Size - $target) / 2)
    $g.DrawImage($now, (New-Object Drawing.Rectangle $at, $at, $target, $target))
    $g.Dispose()
    if ($now -ne $picture) { $now.Dispose() }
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
$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$pictures = foreach ($size in $sizes) { , (New-Picture $size 1) }
for ($i = 0; $i -lt $sizes.Count; $i++) { # taskbar and Start menu, without a colored plate behind
    foreach ($form in '', '_altform-unplated', '_altform-lightunplated') { [IO.File]::WriteAllBytes((Join-Path $assets "Square44x44Logo.targetsize-$($sizes[$i])$form.png"), $pictures[$i]) }
}
if ($Ico) {
    $stream = New-Object IO.MemoryStream
    $writer = New-Object IO.BinaryWriter $stream
    $writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $writer.Write([byte]($sizes[$i] % 256)); $writer.Write([byte]($sizes[$i] % 256)); $writer.Write([uint16]0)
        $writer.Write([uint16]1); $writer.Write([uint16]32); $writer.Write([uint32]$pictures[$i].Length); $writer.Write([uint32]$offset)
        $offset += $pictures[$i].Length
    }
    foreach ($bytes in $pictures) { $writer.Write([byte[]]$bytes) }
    [IO.File]::WriteAllBytes($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Ico), $stream.ToArray())
}
$picture.Dispose()
"created: $((Get-ChildItem $assets).Count) pictures in $assets"