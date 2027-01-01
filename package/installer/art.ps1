# Draws the installer's wizard images into $Out, in the size every Windows display
# scale asks for, so none of them is stretched. logo.png and mark.png are the
# PrisonMP logo and its short form, and shots holds three pictures of the game. package.ps1 runs this before ISCC. The colors
# are those of hub.prison.mp.
param([Parameter(Mandatory = $true)][string]$Out)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$back = '#101317'; $wall = '#3b4450'

function Color([string]$hex, [int]$alpha = 255) {
    [System.Drawing.Color]::FromArgb($alpha, [System.Drawing.ColorTranslator]::FromHtml($hex))
}

# A picture file as wide as $width, with its top left corner at $x, $y.
function Logo($g, [string]$name, [single]$x, [single]$y, [single]$width) {
    $image = [System.Drawing.Image]::FromFile((Join-Path $PSScriptRoot $name))
    $g.DrawImage($image, $x, $y, $width, $width * $image.Height / $image.Width)
    $image.Dispose()
}

function Canvas([int]$width, [int]$height) {
    $bitmap = New-Object System.Drawing.Bitmap $width, $height, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bitmap)
    $g.SmoothingMode = 'AntiAlias'
    $g.PixelOffsetMode = 'HighQuality'
    $g.InterpolationMode = 'HighQualityBicubic'
    $bitmap, $g
}

# The logo and three pictures of the game in a session, on a 202 by 386 grid.
# shots\shot-1.jpg to shot-3.jpg are 432 by 219, enough for the largest scale.
function Draw-Side([int]$width, [int]$height, [string]$file) {
    $bitmap, $g = Canvas $width $height
    $g.ScaleTransform($width / 202, $height / 386)
    $area = New-Object System.Drawing.RectangleF 0, 0, 202, 386
    $fill = New-Object System.Drawing.Drawing2D.LinearGradientBrush $area, (Color '#0b0d10'), (Color $back), 90
    $g.FillRectangle($fill, $area)
    $fill.Dispose()

    Logo $g 'logo.png' 20 28 162

    $edge = New-Object System.Drawing.Pen (Color $wall), 1
    $y = 92
    foreach ($n in 1, 2, 3) {
        $shot = [System.Drawing.Image]::FromFile((Join-Path $PSScriptRoot "shots\shot-$n.jpg"))
        $g.DrawImage($shot, [single]20, [single]$y, [single]162, [single]82)
        $shot.Dispose()
        $g.DrawRectangle($edge, 20, $y, 162, 82)
        $y += 91
    }
    $edge.Dispose()
    $g.Dispose()
    $bitmap.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
}

function Draw-Mark([int]$size, [string]$file) {
    $bitmap, $g = Canvas $size $size
    Logo $g 'mark.png' 0 ($size * 0.24) $size
    $g.Dispose()
    $bitmap.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
}

if (Test-Path $Out) { Remove-Item -Recurse -Force $Out }
$Out = (New-Item -ItemType Directory -Force -Path $Out).FullName
# The image areas at 100, 125, 150, 175, 200, 225 and 250 percent, from Inno
# Setup's help on WizardImageFile and WizardSmallImageFile.
foreach ($size in (202, 386), (269, 515), (336, 643), (403, 772), (430, 824), (498, 953), (534, 1022)) {
    Draw-Side $size[0] $size[1] (Join-Path $Out "side-$($size[0]).png")
}
foreach ($size in 58, 77, 97, 116, 124, 143, 159) { Draw-Mark $size (Join-Path $Out "mark-$size.png") }
