# Deterministic 128x128 indexed PNG for the Vita VPK. Editable vector: app/assets/icon0.svg.
Add-Type -AssemblyName System.Drawing
$iconPath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\app\assets\icon0.png'))
$surface = [Drawing.Bitmap]::new(128, 128)
$canvas = [Drawing.Graphics]::FromImage($surface)
$canvas.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
$canvas.Clear([Drawing.Color]::Transparent)
$background = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#12161b'))
$white = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#e8edf2'))
$blue = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#2b8cff'))
$green = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#3ddc84'))
$round = [Drawing.Drawing2D.GraphicsPath]::new()
$round.AddArc(0,0,48,48,180,90); $round.AddArc(79,0,48,48,270,90)
$round.AddArc(79,79,48,48,0,90); $round.AddArc(0,79,48,48,90,90); $round.CloseFigure()
$canvas.FillPath($background,$round)
$card = [Drawing.PointF[]]@([Drawing.PointF]::new(40,30),[Drawing.PointF]::new(83,30),[Drawing.PointF]::new(95,42),[Drawing.PointF]::new(95,95),[Drawing.PointF]::new(33,95),[Drawing.PointF]::new(33,37))
$canvas.FillPolygon($white,$card)
$canvas.FillRectangle($blue,49,30,30,25); $canvas.FillRectangle($background,60,34,10,15); $canvas.FillRectangle($background,47,77,34,18)
$bluePen = [Drawing.Pen]::new($blue.Color,9); $greenPen = [Drawing.Pen]::new($green.Color,9)
$canvas.DrawArc($bluePen,21,21,86,86,184,134)
$canvas.FillPolygon($blue,[Drawing.PointF[]]@([Drawing.PointF]::new(85,17),[Drawing.PointF]::new(105,40),[Drawing.PointF]::new(76,38)))
$canvas.DrawArc($greenPen,21,21,86,86,4,134)
$canvas.FillPolygon($green,[Drawing.PointF[]]@([Drawing.PointF]::new(43,111),[Drawing.PointF]::new(23,88),[Drawing.PointF]::new(52,90)))
# Vita icon: indexed PNG, transparent index 0, 6x6x6 RGB palette.
$indexed = [Drawing.Bitmap]::new(128,128,[Drawing.Imaging.PixelFormat]::Format8bppIndexed)
$palette = $indexed.Palette; $palette.Entries[0] = [Drawing.Color]::Transparent
for($r=0;$r -lt 6;$r++){for($g=0;$g -lt 6;$g++){for($b=0;$b -lt 6;$b++){
    $palette.Entries[1+36*$r+6*$g+$b] = [Drawing.Color]::FromArgb(255,51*$r,51*$g,51*$b)
}}}
$indexed.Palette = $palette
$palette = $indexed.Palette
$palette.Entries[217] = $background.Color; $palette.Entries[218] = $white.Color
$palette.Entries[219] = $blue.Color; $palette.Entries[220] = $green.Color
$indexed.Palette = $palette
$pixels = $indexed.LockBits([Drawing.Rectangle]::new(0,0,128,128),[Drawing.Imaging.ImageLockMode]::WriteOnly,[Drawing.Imaging.PixelFormat]::Format8bppIndexed)
$data = [byte[]]::new($pixels.Stride*128)
for($y=0;$y -lt 128;$y++){for($x=0;$x -lt 128;$x++){
    $c=$surface.GetPixel($x,$y)
    if($c.A -ge 128){
        $index = 1+36*[Math]::Round($c.R/51)+6*[Math]::Round($c.G/51)+[Math]::Round($c.B/51)
        if($c.ToArgb() -eq $background.Color.ToArgb()){$index=217}
        elseif($c.ToArgb() -eq $white.Color.ToArgb()){$index=218}
        elseif($c.ToArgb() -eq $blue.Color.ToArgb()){$index=219}
        elseif($c.ToArgb() -eq $green.Color.ToArgb()){$index=220}
        $data[$y*$pixels.Stride+$x]=$index
    }
}}
[Runtime.InteropServices.Marshal]::Copy($data,0,$pixels.Scan0,$data.Length)
$indexed.UnlockBits($pixels); $indexed.Save($iconPath,[Drawing.Imaging.ImageFormat]::Png)
$canvas.Dispose(); $surface.Dispose(); $indexed.Dispose(); $round.Dispose(); $bluePen.Dispose(); $greenPen.Dispose()
$background.Dispose(); $white.Dispose(); $blue.Dispose(); $green.Dispose()
Write-Output $iconPath
