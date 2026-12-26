# Draws the installer's wizard images into $Out, in the size every Windows display
# scale asks for, so none of them is stretched. logo.png and mark.png are the
# PrisonMP logo and its short form. package.ps1 runs this before ISCC. The colors
# are those of hub.prison.mp.
param([Parameter(Mandatory = $true)][string]$Out)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$back = '#101317'; $panel = '#181c22'; $accent = '#ff7a1a'
$wall = '#3b4450'; $item = '#2c343e'
# Up to eight players, so eight pointers.
$players = '#5fd08a', '#f2c14e', '#6cb4f5', '#ea6fa3', '#b794f6', '#57d3cf', '#ef6a5b'

function Color([string]$hex, [int]$alpha = 255) {
    [System.Drawing.Color]::FromArgb($alpha, [System.Drawing.ColorTranslator]::FromHtml($hex))
}

function Box($g, [string]$hex, [single]$x, [single]$y, [single]$w, [single]$h, [int]$alpha = 255) {
    $brush = New-Object System.Drawing.SolidBrush (Color $hex $alpha)
    $g.FillRectangle($brush, $x, $y, $w, $h)
    $brush.Dispose()
}

# A picture file as wide as $width, with its top left corner at $x, $y.
function Logo($g, [string]$name, [single]$x, [single]$y, [single]$width) {
    $image = [System.Drawing.Image]::FromFile((Join-Path $PSScriptRoot $name))
    $g.DrawImage($image, $x, $y, $width, $width * $image.Height / $image.Width)
    $image.Dispose()
}

function Pointer($g, [string]$hex, [single]$x, [single]$y, [single]$scale = 1) {
    $state = $g.Save()
    $g.TranslateTransform($x, $y)
    $g.ScaleTransform($scale, $scale)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    [System.Drawing.PointF[]]$points = foreach ($p in (0, 0), (0, 13), (3.4, 10), (5.8, 15), (8, 14), (5.7, 9.2), (10, 9)) {
        New-Object System.Drawing.PointF $p[0], $p[1]
    }
    $path.AddPolygon($points)
    $pen = New-Object System.Drawing.Pen (Color '#0b0d10'), 2.4
    $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
    $brush = New-Object System.Drawing.SolidBrush (Color $hex)
    $g.DrawPath($pen, $path)
    $g.FillPath($brush, $path)
    $path.Dispose(); $pen.Dispose(); $brush.Dispose()
    $g.Restore($state)
}

function Canvas([int]$width, [int]$height) {
    $bitmap = New-Object System.Drawing.Bitmap $width, $height, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bitmap)
    $g.SmoothingMode = 'AntiAlias'
    $g.PixelOffsetMode = 'HighQuality'
    $g.InterpolationMode = 'HighQualityBicubic'
    $bitmap, $g
}

# A prison from above with everybody's pointer in it, on a 202 by 386 grid.
function Draw-Side([int]$width, [int]$height, [string]$file) {
    $bitmap, $g = Canvas $width $height
    $g.ScaleTransform($width / 202, $height / 386)
    $area = New-Object System.Drawing.RectangleF 0, 0, 202, 386
    $fill = New-Object System.Drawing.Drawing2D.LinearGradientBrush $area, (Color '#0b0d10'), (Color $back), 90
    $g.FillRectangle($fill, $area)
    $fill.Dispose()
    $fade = New-Object System.Drawing.Drawing2D.LinearGradientBrush $area, (Color '#ffffff' 12), (Color '#ffffff' 0), 90
    for ($x = 0; $x -lt 202; $x += 26) { $g.FillRectangle($fade, [single]$x, [single]0, [single]3, [single]386) }
    $fade.Dispose()

    Logo $g 'logo.png' 20 28 162

    # Floors, then walls with a door in every room.
    Box $g $panel 20 92 162 264
    Box $g '#1d232b' 20 136 162 24
    Box $g '#1d232b' 20 292 162 22
    foreach ($x in 20, 60.5, 101, 141.5) {
        Box $g $item ($x + 8) 98 11 24; Box $g '#46515e' ($x + 8) 98 11 7
        Box $g $item ($x + 27) 98 8 8
        Box $g $item ($x + 8) 326 11 24; Box $g '#46515e' ($x + 8) 343 11 7
        Box $g $item ($x + 27) 342 8 8
    }
    # The canteen.
    foreach ($y in 180, 210, 240) { Box $g $item 34 $y 46 9; Box $g '#232a33' 34 ($y - 6) 46 3; Box $g '#232a33' 34 ($y + 12) 46 3 }
    # The yard, with a new block going up in it.
    Box $g '#1a2621' 101 160 81 132
    foreach ($spot in (112, 172), (168, 178), (110, 276)) { Box $g '#28503a' $spot[0] $spot[1] 7 7 }
    Box $g $accent 122 200 48 60 38
    $plan = New-Object System.Drawing.Pen (Color $accent), 1.6
    $plan.DashPattern = [single[]](3, 2)
    $g.DrawRectangle($plan, 122, 200, 48, 60)
    $g.DrawLine($plan, 146, 200, 146, 260)
    $g.DrawLine($plan, 122, 230, 170, 230)
    $plan.Dispose()

    foreach ($wallBox in (20, 92, 162, 4), (20, 352, 162, 4), (20, 92, 4, 264), (178, 92, 4, 264)) { Box $g $wall $wallBox[0] $wallBox[1] $wallBox[2] $wallBox[3] }
    foreach ($x in 58.5, 99, 139.5) { Box $g $wall $x 92 3 44; Box $g $wall $x 314 3 42 }
    foreach ($y in 133, 313) {
        Box $g $wall 20 $y 162 3
        foreach ($x in 20, 60.5, 101, 141.5) { Box $g '#232a33' ($x + 23) $y 12 3 }
    }
    foreach ($y in 158, 290) { Box $g $wall 20 $y 162 3; Box $g '#232a33' 52 $y 14 3; Box $g '#232a33' 134 $y 16 3 }
    Box $g $wall 98 158 3 134
    Box $g '#232a33' 98 216 3 18
    # The way in.
    Box $g $accent 92 352 18 4

    $at = (47, 112), (118, 142), (163, 106), (64, 190), (42, 250), (158, 296), (84, 326)
    for ($i = 0; $i -lt $players.Count; $i++) { Pointer $g $players[$i] $at[$i][0] $at[$i][1] }
    Pointer $g $accent 143 226 1.35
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
