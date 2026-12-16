<#
.SYNOPSIS
  Regenerates the application icon files from the SVG sources in assets/icons.

.DESCRIPTION
  Renders every SVG to transparent PNG files with headless Chrome (or Edge), one render per size,
  then runs scripts/build_icons.py (Python 3 with Pillow) to write
    assets/icons/video-compare-<name>.ico   (sizes 256, 128, 64, 48, 32, 24, 16)
    src/app_icons_data.h                    (64x64 RGBA window icon pixels)
  Both outputs are committed, so building video-compare never needs Chrome or Python;
  run this script only when an SVG in assets/icons changes.

.PARAMETER WorkDir
  Scratch folder for the rendered PNG files (default: $env:TEMP\video-compare-icons).

.PARAMETER Browser
  Path of chrome.exe or msedge.exe. Default: Chrome, then Edge, from their usual install folders.

.PARAMETER Python
  Python 3 executable with Pillow (default: the first of python, py and the usual install folders that can import PIL).
#>
param(
  [string]$WorkDir = (Join-Path $env:TEMP 'video-compare-icons'),
  [string]$Browser = '',
  [string]$Python = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$iconDir = Join-Path $repo 'assets\icons'

if (-not $Browser) {
  $candidates = @(
    'C:\Program Files\Google\Chrome\Application\chrome.exe',
    'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
    'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
    'C:\Program Files\Microsoft\Edge\Application\msedge.exe'
  )
  $Browser = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $Browser -or -not (Test-Path $Browser)) {
  throw 'Neither Chrome nor Edge was found; pass -Browser <path to chrome.exe or msedge.exe>.'
}

# Icon name -> SVG used at 256, 128 and 64 pixels, and SVG used at 48 pixels and below.
$icons = [ordered]@{
  loupe    = @{ Full = 'icon-4-loupe.svg';    Small = 'icon-4-loupe-small.svg' }
  split    = @{ Full = 'icon-1-split.svg';    Small = 'icon-1-split.svg' }
  pixels   = @{ Full = 'icon-3-pixels.svg';   Small = 'icon-3-pixels.svg' }
  diagonal = @{ Full = 'icon-5-diagonal.svg'; Small = 'icon-5-diagonal.svg' }
}
$sizes = 256, 128, 64, 48, 32, 24, 16

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$profileDir = Join-Path $WorkDir 'profile'
$workUrl = 'file:///' + ($WorkDir -replace '\\', '/')

foreach ($name in $icons.Keys) {
  foreach ($size in $sizes) {
    $svgName = if ($size -le 48) { $icons[$name].Small } else { $icons[$name].Full }
    $svgPath = Join-Path $iconDir $svgName
    if (-not (Test-Path $svgPath)) { throw "Missing $svgPath" }
    $svgUrl = 'file:///' + ($svgPath -replace '\\', '/')
    $page = Join-Path $WorkDir "$name-$size.html"
    $png = Join-Path $WorkDir "$name-$size.png"
    if (Test-Path $png) { Remove-Item $png -Force }
    $html = "<!DOCTYPE html><html><head><meta charset=`"utf-8`"><style>html,body{margin:0;padding:0;background:transparent;overflow:hidden}img{display:block;width:${size}px;height:${size}px}</style></head><body><img src=`"$svgUrl`" width=`"$size`" height=`"$size`"></body></html>"
    [System.IO.File]::WriteAllText($page, $html, (New-Object System.Text.UTF8Encoding($false)))
    # Start-Process -Wait: a direct call returns before the screenshot is written.
    Start-Process -Wait -WindowStyle Hidden -FilePath $Browser -ArgumentList @(
      '--headless=new', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1',
      '--default-background-color=00000000',
      "--user-data-dir=$profileDir",
      "--screenshot=$png",
      "--window-size=$size,$size",
      "$workUrl/$name-$size.html")
    if (-not (Test-Path $png)) { throw "The browser did not write $png" }
    Write-Host "rendered $name-$size.png"
  }
}

if (-not $Python) {
  $pythonCandidates = @('python', 'py') + @(Get-ChildItem -Path "$env:LOCALAPPDATA\Programs\Python\Python3*\python.exe", 'C:\Python3*\python.exe' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
  foreach ($candidate in $pythonCandidates) {
    try {
      & $candidate -I -c 'import PIL' 2>$null
      if ($LASTEXITCODE -eq 0) { $Python = $candidate; break }
    } catch { }
  }
}
if (-not $Python) { throw 'No Python 3 with Pillow found; pass -Python <path to python.exe> (pip install pillow).' }
Write-Host "Using Python: $Python"

# The browser may enforce a minimum window size; build_icons.py crops to the top-left size x size area.
$script = Join-Path $PSScriptRoot 'build_icons.py'
& $Python -I $script --work-dir $WorkDir --icon-dir $iconDir --header (Join-Path $repo 'src\app_icons_data.h')
if ($LASTEXITCODE -ne 0) { throw "build_icons.py failed with exit code $LASTEXITCODE" }
Write-Host "Done. Commit assets/icons/video-compare-*.ico and src/app_icons_data.h."
