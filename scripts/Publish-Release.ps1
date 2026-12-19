<#
.SYNOPSIS
  Builds the release packages of video-compare Mod by Rafmib on this machine and, only with -Upload, publishes them as a GitHub release.

.DESCRIPTION
  Runs on this machine; .github/workflows/release.yml also runs it, without -Upload, to prepare a draft release from a pushed tag. The script:
    1. reads the release version from src/version.cpp (VersionInfo::mod_version, "<upstream date>-mod.<n>"),
    2. checks the git tree (clean, HEAD tagged) and that OutDir is new or empty,
    3. builds with the normal make command (skip with -NoBuild; -ExeDir takes the executables from another folder),
    4. strips copies of video-compare.exe, video-compare-shell.exe and video-compare-update.exe into a staging folder and scans them with scripts\Check-Defender.ps1
       (a flagged file aborts the script; nothing is ever excluded from Defender),
    5. finds the DLLs the executables need (objdump -p, transitively) in the FFmpeg, SDL2 and SDL2_ttf folders of the repository,
    6. writes into OutDir:
         video-compare-<version>-win64-app.zip        the three executables, LICENSE.md, README.md, licenses\
         video-compare-ffmpeg-<ffmpeg>-win64.zip      the FFmpeg, SDL2 and SDL2_ttf DLLs (and the FFmpeg licenses)
         video-compare-<version>-win64-portable.zip   both together plus an empty portable.txt
         video-compare-<version>-win64-setup.exe      NSIS installer (packaging\installer.nsi), scanned with Defender too
         update.json                                  version, notes, and file name, size, SHA-256 of the app and FFmpeg packages
    7. with -Upload: creates a draft GitHub release tagged <version> with the gh command-line tool, uploads every file, then publishes it.
       Without -Upload nothing is sent anywhere.

  NSIS (makensis.exe) is downloaded once into build-deps\nsis-<version>\ (pinned version, SHA-256 checked) when it is missing.
  The whole thing needs: the w64devkit and dependency folders of the repository (see download_and_extract_windows_deps.sh), PowerShell 5.1 or later,
  and for -Upload the GitHub CLI (gh auth login done once).

.PARAMETER Version
  Release version. Defaults to the one in src/version.cpp; when given it must equal it (the executables print the source value).

.PARAMETER OutDir
  Folder that receives the packages. Must not exist or must be empty.

.PARAMETER Notes
  Release notes: a text, or the path of a UTF-8 text/Markdown file. Defaults to a one-line text.

.PARAMETER Upload
  Create the GitHub release and upload the files (off by default).

.PARAMETER Repo
  GitHub repository (owner/name) that receives the release.

.PARAMETER NoBuild
  Do not run make; use the executables already built.

.PARAMETER ExeDir
  Folder that holds video-compare.exe, video-compare-shell.exe and video-compare-update.exe (default: the repository root).

.PARAMETER Jobs
  Parallel jobs of make (default 16).

.EXAMPLE
  powershell -NoProfile -File scripts\Publish-Release.ps1 -OutDir D:\release\out -Notes "Settings screen and installer."

.EXAMPLE
  powershell -NoProfile -File scripts\Publish-Release.ps1 -NoBuild -OutDir D:\release\out -Notes release-notes.md -Upload
#>
[CmdletBinding()]
param(
  [string]$Version,
  [Parameter(Mandatory = $true)][string]$OutDir,
  [string]$Notes = '',
  [switch]$Upload,
  [string]$Repo = 'rafmib/video-compare-Mod-by-Rafmib',
  [switch]$NoBuild,
  [string]$ExeDir,
  [int]$Jobs = 16
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

# Pinned NSIS (official SourceForge release). Update the version and the hash together.
$NsisVersion = '3.11'
$NsisUrl = 'https://downloads.sourceforge.net/project/nsis/NSIS%203/3.11/nsis-3.11.zip'
$NsisSha256 = 'c7d27f780ddb6cffb4730138cd1591e841f4b7edb155856901cdf5f214394fa1'

$RepoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).ProviderPath
$BuildDeps = Join-Path $RepoRoot 'build-deps'

function Write-Step([string]$Text) { Write-Host ''; Write-Host "== $Text" }

# Runs a native program, never throws on stderr output, returns the exit code and the combined output lines.
function Invoke-Native([string]$File, [string[]]$Arguments) {
  $previous = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  try {
    $lines = @(& $File @Arguments 2>&1 | ForEach-Object { "$_" })
  } finally {
    $ErrorActionPreference = $previous
  }
  return [pscustomobject]@{ ExitCode = $LASTEXITCODE; Output = $lines }
}

function Get-Sha256([string]$Path) {
  $stream = [System.IO.File]::OpenRead($Path)
  try {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { $hash = $sha.ComputeHash($stream) } finally { $sha.Dispose() }
  } finally {
    $stream.Dispose()
  }
  return (($hash | ForEach-Object { $_.ToString('x2') }) -join '')
}

# Writes a zip whose entries use forward slashes (Compress-Archive of Windows PowerShell 5.1 does not).
# Items: list of @{ Source = <file path>; Entry = <name inside the zip> }.
function New-ZipArchive([string]$ZipPath, $Items) {
  Add-Type -AssemblyName System.IO.Compression
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
  $zip = [System.IO.Compression.ZipFile]::Open($ZipPath, [System.IO.Compression.ZipArchiveMode]::Create)
  try {
    foreach ($item in ($Items | Sort-Object { $_.Entry })) {
      $entry = $zip.CreateEntry($item.Entry, [System.IO.Compression.CompressionLevel]::Optimal)
      $entry.LastWriteTime = (Get-Item -LiteralPath $item.Source).LastWriteTime
      $in = [System.IO.File]::OpenRead($item.Source)
      try {
        $out = $entry.Open()
        try { $in.CopyTo($out) } finally { $out.Dispose() }
      } finally {
        $in.Dispose()
      }
    }
  } finally {
    $zip.Dispose()
  }
}

# Items of every file below a folder, with entry names relative to $Base (forward slashes, optional prefix).
function Get-FolderItems([string]$Folder, [string]$Base, [string]$Prefix) {
  $baseFull = (Resolve-Path -LiteralPath $Base).ProviderPath.TrimEnd('\')
  $items = @()
  foreach ($file in Get-ChildItem -LiteralPath $Folder -Recurse -File) {
    $relative = $file.FullName.Substring($baseFull.Length + 1).Replace('\', '/')
    $items += @{ Source = $file.FullName; Entry = ($Prefix + $relative) }
  }
  return $items
}

function Get-ZipEntryNames([string]$ZipPath) {
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  $zip = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
  try { return @($zip.Entries | ForEach-Object { $_.FullName }) } finally { $zip.Dispose() }
}

# ---------------------------------------------------------------------------------------------------------------------------------
Write-Step 'Version'
$versionSource = Get-Content -LiteralPath (Join-Path $RepoRoot 'src\version.cpp') -Raw
if ($versionSource -notmatch 'VersionInfo::mod_version\s*=\s*"([^"]+)"') { throw 'VersionInfo::mod_version not found in src\version.cpp' }
$sourceVersion = $Matches[1]
if ([string]::IsNullOrEmpty($Version)) { $Version = $sourceVersion }
if ($Version -ne $sourceVersion) { throw "-Version $Version differs from src\version.cpp ($sourceVersion): the executables would print the wrong version. Edit src\version.cpp first." }
if ($Version -notmatch '^\d{8}-mod\.\d+$') { throw "Version [$Version] does not have the form YYYYMMDD-mod.<n>" }
$viVersion = ($Version -replace '^(\d{4})(\d{2})(\d{2})-mod\.(\d+)$', '$1.$2$3.$4.0')
Write-Host "Release version: $Version (file version $viVersion)"

Write-Step 'Output folder and git state'
$OutDir = [System.IO.Path]::GetFullPath($(if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path (Get-Location).ProviderPath $OutDir }))
if (Test-Path -LiteralPath $OutDir) {
  if (-not (Test-Path -LiteralPath $OutDir -PathType Container)) { throw "OutDir is a file: $OutDir" }
  if (@(Get-ChildItem -LiteralPath $OutDir -Force).Count -gt 0) { throw "OutDir is not empty: $OutDir" }
}
$git = Get-Command git -ErrorAction SilentlyContinue
$headSha = ''
if ($null -eq $git) {
  Write-Warning 'git was not found: the tree and the tag are not checked.'
  if ($Upload) { throw 'git is required with -Upload.' }
} else {
  $status = Invoke-Native $git.Source @('-C', $RepoRoot, 'status', '--porcelain')
  if ($status.ExitCode -ne 0) { throw 'git status failed.' }
  if (@($status.Output).Count -gt 0) {
    if ($Upload) { throw 'The git tree is not clean: commit your changes before publishing a release.' }
    Write-Warning 'The git tree is not clean: this build is not reproducible from a commit (fine for a dry run).'
  }
  $head = Invoke-Native $git.Source @('-C', $RepoRoot, 'rev-parse', 'HEAD')
  $headSha = ($head.Output | Select-Object -First 1)
  $tagsAtHead = Invoke-Native $git.Source @('-C', $RepoRoot, 'tag', '--points-at', 'HEAD')
  if (@($tagsAtHead.Output) -notcontains $Version) {
    $message = "HEAD is not tagged $Version (create it with: git tag $Version)."
    if ($Upload) {
      $existing = Invoke-Native $git.Source @('-C', $RepoRoot, 'rev-parse', '-q', '--verify', "refs/tags/$Version")
      if ($existing.ExitCode -eq 0) { throw "The tag $Version exists but does not point at HEAD." }
      Write-Warning "$message The release will create the tag on the remote at HEAD ($headSha), which must be pushed first."
      $contained = Invoke-Native $git.Source @('-C', $RepoRoot, 'branch', '-r', '--contains', 'HEAD')
      if (@($contained.Output | Where-Object { $_.Trim() }).Count -eq 0) { throw 'HEAD is not on any remote branch: push it before publishing.' }
    } else {
      Write-Warning $message
    }
  }
}

# ---------------------------------------------------------------------------------------------------------------------------------
Write-Step 'Tools and dependency folders'
$toolBin = Join-Path $BuildDeps 'w64devkit\bin'
$objdump = Join-Path $toolBin 'objdump.exe'
$strip = Join-Path $toolBin 'strip.exe'
$make = Join-Path $toolBin 'make.exe'
foreach ($tool in @($objdump, $strip, $make)) {
  if (-not (Test-Path -LiteralPath $tool)) { throw "Missing $tool (extract the w64devkit of the repository: see download_and_extract_windows_deps.sh)." }
}

# The same FFmpeg tree the makefile picks: the pinned one of windows_deps.mk, else the newest extracted one.
$depsText = Get-Content -LiteralPath (Join-Path $RepoRoot 'windows_deps.mk') -Raw
$ffmpegDir = $null
if ($depsText -match 'GYAN_FFMPEG_VERSION\s*:=\s*(\S+)' ) {
  $pinned = $Matches[1]
  $variant = 'full_build-shared'
  if ($depsText -match 'GYAN_FFMPEG_VARIANT\s*:=\s*(\S+)') { $variant = $Matches[1] }
  $candidate = Join-Path $RepoRoot "ffmpeg-$pinned-$variant"
  if (Test-Path -LiteralPath $candidate) { $ffmpegDir = $candidate }
}
if ($null -eq $ffmpegDir) {
  $found = @(Get-ChildItem -LiteralPath $RepoRoot -Directory -Filter 'ffmpeg-*-full_build-shared' | Sort-Object Name | Select-Object -Last 1)
  if ($found.Count -eq 0) { throw 'No ffmpeg-*-full_build-shared folder in the repository root.' }
  $ffmpegDir = $found[0].FullName
}
if ((Split-Path -Leaf $ffmpegDir) -notmatch '^ffmpeg-(\d[^-]*)-') { throw "Cannot read the FFmpeg version from the folder name $ffmpegDir" }
$ffmpegVersion = $Matches[1]
$sdlBin = @(Get-Item -Path (Join-Path $RepoRoot 'SDL2-devel-*-mingw\SDL2-*\x86_64-w64-mingw32\bin') -ErrorAction SilentlyContinue | Select-Object -Last 1)
$ttfBin = @(Get-Item -Path (Join-Path $RepoRoot 'SDL2_ttf-devel-*-mingw\SDL2_ttf-*\x86_64-w64-mingw32\bin') -ErrorAction SilentlyContinue | Select-Object -Last 1)
if ($sdlBin.Count -eq 0 -or $ttfBin.Count -eq 0) { throw 'The SDL2 or SDL2_ttf development folder is missing from the repository root.' }
$depBins = @((Join-Path $ffmpegDir 'bin'), $sdlBin[0].FullName, $ttfBin[0].FullName)
Write-Host "FFmpeg $ffmpegVersion : $ffmpegDir"

# ---------------------------------------------------------------------------------------------------------------------------------
if (-not $NoBuild) {
  Write-Step "Build (make -j$Jobs)"
  $oldPath = $env:PATH
  Push-Location -LiteralPath $RepoRoot
  try {
    $env:PATH = "$toolBin;$env:PATH"
    $result = Invoke-Native $make @("-j$Jobs")
    $result.Output | Select-Object -Last 8 | ForEach-Object { Write-Host $_ }
    if ($result.ExitCode -ne 0) { throw "make failed with exit code $($result.ExitCode)." }
  } finally {
    $env:PATH = $oldPath
    Pop-Location
  }
}

if ([string]::IsNullOrEmpty($ExeDir)) { $ExeDir = $RepoRoot }
$ExeDir = (Resolve-Path -LiteralPath $ExeDir).ProviderPath
$exeNames = @('video-compare.exe', 'video-compare-shell.exe', 'video-compare-update.exe')
foreach ($name in $exeNames) {
  if (-not (Test-Path -LiteralPath (Join-Path $ExeDir $name) -PathType Leaf)) { throw "Missing $name in $ExeDir (build first, or point -ExeDir at the folder that has it)." }
}

# ---------------------------------------------------------------------------------------------------------------------------------
Write-Step 'Staging'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$stagingRoot = Join-Path $OutDir '_staging'
$payload = Join-Path $stagingRoot 'payload'     # what the setup program installs and the portable zip carries (no marker file)
New-Item -ItemType Directory -Force -Path $payload | Out-Null
try {
  foreach ($name in $exeNames) {
    Copy-Item -LiteralPath (Join-Path $ExeDir $name) -Destination (Join-Path $payload $name)
    $r = Invoke-Native $strip @('-s', (Join-Path $payload $name))
    if ($r.ExitCode -ne 0) { throw "strip failed on $name : $($r.Output -join ' ')" }
    Write-Host ("{0}: {1:N0} bytes after strip" -f $name, (Get-Item -LiteralPath (Join-Path $payload $name)).Length)
  }
  foreach ($doc in @('LICENSE.md', 'README.md')) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot $doc) -Destination (Join-Path $payload $doc)
  }
  Copy-Item -LiteralPath (Join-Path $RepoRoot 'licenses') -Destination (Join-Path $payload 'licenses') -Recurse
  $ffmpegSource = Join-Path $RepoRoot 'licenses\FFMPEG-SOURCE.txt'
  if (-not (Test-Path -LiteralPath $ffmpegSource)) {
    $message = 'licenses\FFMPEG-SOURCE.txt (the FFmpeg source manifest generated by download_and_extract_windows_deps.sh) is missing: the GPL source information is not in the packages.'
    if ($Upload) { throw $message }
    Write-Warning $message
  }

  Write-Step 'Windows Defender scan of the executables'
  $defender = Join-Path $PSScriptRoot 'Check-Defender.ps1'
  $scan = Invoke-Native 'powershell.exe' (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $defender) + @($exeNames | ForEach-Object { Join-Path $payload $_ }))
  $scan.Output | ForEach-Object { Write-Host $_ }
  if ($scan.ExitCode -ne 0) { throw 'Windows Defender flagged an executable (or it was quarantined): stop and look into it. Nothing was uploaded.' }

  # --- DLLs: everything the executables import, transitively, that lives in the dependency folders --------------------------------
  Write-Step 'DLL list (objdump -p)'
  $depDlls = @{}
  foreach ($bin in $depBins) {
    foreach ($dll in Get-ChildItem -LiteralPath $bin -Filter '*.dll') { $depDlls[$dll.Name.ToLowerInvariant()] = $dll.FullName }
  }
  $needed = @{}                 # lower-case name -> full path of the file to ship
  $system = @{}                 # imports found nowhere in the dependency folders (Windows DLLs)
  $queue = New-Object System.Collections.Queue
  foreach ($name in $exeNames) { $queue.Enqueue((Join-Path $payload $name)) }
  while ($queue.Count -gt 0) {
    $file = $queue.Dequeue()
    $dump = Invoke-Native $objdump @('-p', $file)
    if ($dump.ExitCode -ne 0) { throw "objdump failed on $file" }
    foreach ($line in $dump.Output) {
      if ($line -match 'DLL Name:\s*(\S+)') {
        $imported = $Matches[1].ToLowerInvariant()
        if ($depDlls.ContainsKey($imported)) {
          if (-not $needed.ContainsKey($imported)) { $needed[$imported] = $depDlls[$imported]; $queue.Enqueue($depDlls[$imported]) }
        } elseif (-not $system.ContainsKey($imported)) {
          $system[$imported] = $true
        }
      }
    }
  }
  $missingSystem = @($system.Keys | Where-Object { ($_ -notmatch '^api-ms-win-') -and -not (Test-Path -LiteralPath (Join-Path $env:SystemRoot "System32\$_")) })
  if ($missingSystem.Count -gt 0) { throw ('Imports found neither in the dependency folders nor in System32: ' + ($missingSystem -join ', ')) }
  Write-Host ("Shipped DLLs ({0}): {1}" -f $needed.Count, ((@($needed.Values | ForEach-Object { Split-Path -Leaf $_ }) | Sort-Object) -join ' '))
  Write-Host ("Windows DLLs (not shipped): {0}" -f (($system.Keys | Sort-Object) -join ' '))
  foreach ($path in $needed.Values) { Copy-Item -LiteralPath $path -Destination (Join-Path $payload (Split-Path -Leaf $path)) }

  # A start-up smoke test of the staged copy: it only starts if every DLL it needs sits next to it.
  Write-Step 'Staged executable start-up check (--version)'
  $smoke = Invoke-Native (Join-Path $payload 'video-compare.exe') @('--version')
  $smoke.Output | Select-Object -First 3 | ForEach-Object { Write-Host $_ }
  if ($smoke.ExitCode -ne 0) { throw "The staged video-compare.exe does not start (exit code $($smoke.ExitCode)): a DLL is probably missing." }
  if (($smoke.Output -join ' ') -notmatch [regex]::Escape($Version)) {
    throw "The staged video-compare.exe prints [$($smoke.Output -join ' ')] for --version, which does not contain ${Version}: rebuild (the executable is older than src\version.cpp)."
  }

  # --- zip packages -----------------------------------------------------------------------------------------------------------
  Write-Step 'Packages'
  $appZipName = "video-compare-$Version-win64-app.zip"
  $ffmpegZipName = "video-compare-ffmpeg-$ffmpegVersion-win64.zip"
  $portableZipName = "video-compare-$Version-win64-portable.zip"
  $setupName = "video-compare-$Version-win64-setup.exe"
  $dllNames = @($needed.Values | ForEach-Object { Split-Path -Leaf $_ })

  $appItems = @()
  foreach ($name in $exeNames + @('LICENSE.md', 'README.md')) { $appItems += @{ Source = (Join-Path $payload $name); Entry = $name } }
  $appItems += Get-FolderItems (Join-Path $payload 'licenses') $payload ''
  $ffmpegItems = @()
  foreach ($name in $dllNames) { $ffmpegItems += @{ Source = (Join-Path $payload $name); Entry = $name } }
  foreach ($license in @('LICENSE-FFmpeg-GPL-3.0.txt', 'FFMPEG-SOURCE.txt', 'LICENSE-SDL2-Zlib.txt', 'LICENSE-SDL2_ttf-Zlib.txt')) {
    $path = Join-Path $payload "licenses\$license"
    if (Test-Path -LiteralPath $path) { $ffmpegItems += @{ Source = $path; Entry = "licenses/$license" } }
  }
  $markerPath = Join-Path $stagingRoot 'portable.txt'
  [System.IO.File]::WriteAllBytes($markerPath, (New-Object byte[] 0))
  $portableItems = @(Get-FolderItems $payload $payload '') + @(@{ Source = $markerPath; Entry = 'portable.txt' })

  New-ZipArchive (Join-Path $OutDir $appZipName) $appItems
  New-ZipArchive (Join-Path $OutDir $ffmpegZipName) $ffmpegItems
  New-ZipArchive (Join-Path $OutDir $portableZipName) $portableItems

  # --- installer --------------------------------------------------------------------------------------------------------------
  Write-Step "Installer (NSIS $NsisVersion)"
  $nsisDir = Join-Path $BuildDeps "nsis-$NsisVersion"
  $makensis = Join-Path $nsisDir 'makensis.exe'
  if (-not (Test-Path -LiteralPath $makensis)) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $downloadDir = Join-Path $BuildDeps "nsis-$NsisVersion-download"
    $unpackDir = Join-Path $BuildDeps "nsis-$NsisVersion-unpack"
    foreach ($dir in @($downloadDir, $unpackDir)) {
      if (Test-Path -LiteralPath $dir) { throw "$dir exists from an earlier attempt: delete that folder (it holds only the download) and run again." }
    }
    New-Item -ItemType Directory -Path $downloadDir | Out-Null
    $zipPath = Join-Path $downloadDir "nsis-$NsisVersion.zip"
    Write-Host "Downloading $NsisUrl"
    # SourceForge answers a browser-like client (Invoke-WebRequest) with an HTML page, so use the curl.exe of Windows when there is one.
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    if (Test-Path -LiteralPath $curl) {
      $dl = Invoke-Native $curl @('-L', '-f', '-sS', '-o', $zipPath, $NsisUrl)
      if ($dl.ExitCode -ne 0) { throw "Download failed: $($dl.Output -join ' ')" }
    } else {
      Invoke-WebRequest -UseBasicParsing -UserAgent 'curl/8' -Uri $NsisUrl -OutFile $zipPath
    }
    $actual = Get-Sha256 $zipPath
    if ($actual -ne $NsisSha256) { throw "NSIS download hash mismatch: expected $NsisSha256, got $actual. The file was left in $downloadDir for inspection." }
    New-Item -ItemType Directory -Path $unpackDir | Out-Null
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $unpackDir)
    $inner = Join-Path $unpackDir "nsis-$NsisVersion"
    if (-not (Test-Path -LiteralPath (Join-Path $inner 'makensis.exe'))) { throw "makensis.exe not found in the NSIS archive ($inner)." }
    Move-Item -LiteralPath $inner -Destination $nsisDir
    Remove-Item -LiteralPath $unpackDir -Recurse -Force
    Remove-Item -LiteralPath $downloadDir -Recurse -Force
  }

  # The uninstaller removes the Explorer menu keys of the extensions listed in the script: it must equal src\explorer_extensions.h.
  $nsiPath = Join-Path $RepoRoot 'packaging\installer.nsi'
  $nsiText = Get-Content -LiteralPath $nsiPath -Raw
  $headerText = Get-Content -LiteralPath (Join-Path $RepoRoot 'src\explorer_extensions.h') -Raw
  if ($headerText -notmatch '(?s)explorer_all_extensions\(\)\s*\{.*?=\s*\{([^}]*)\}') { throw 'explorer_all_extensions() not found in src\explorer_extensions.h' }
  $headerExt = @([regex]::Matches($Matches[1], '"(\.[^"]+)"') | ForEach-Object { $_.Groups[1].Value })
  $nsiExt = @([regex]::Matches($nsiText, '(?m)^\s*!insertmacro VC_EXT "(\.[^"]+)"') | ForEach-Object { $_.Groups[1].Value })
  if (($headerExt -join ' ') -ne ($nsiExt -join ' ')) { throw ("packaging\installer.nsi removes the menu keys of [{0}] but src\explorer_extensions.h lists [{1}]: update the VC_EXT lines." -f ($nsiExt -join ' '), ($headerExt -join ' ')) }

  $setupPath = Join-Path $OutDir $setupName
  $nsisArgs = @('/V2', "/DVERSION=$Version", "/DVI_VERSION=$viVersion", "/DSTAGE=$payload",
                "/DICON_FILE=$(Join-Path $RepoRoot 'assets\icons\video-compare-split.ico')", "/DOUTFILE=$setupPath", $nsiPath)
  $nsis = Invoke-Native $makensis $nsisArgs
  $nsis.Output | Select-Object -Last 12 | ForEach-Object { Write-Host $_ }
  if ($nsis.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $setupPath)) { throw "makensis failed (exit code $($nsis.ExitCode))." }

  Write-Step 'Windows Defender scan of the installer'
  $scan = Invoke-Native 'powershell.exe' @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $defender, $setupPath)
  $scan.Output | ForEach-Object { Write-Host $_ }
  if ($scan.ExitCode -ne 0) { throw 'Windows Defender flagged the installer (or it was quarantined): stop and look into it. Nothing was uploaded.' }

  # --- update.json and notes ---------------------------------------------------------------------------------------------------
  Write-Step 'update.json'
  $notesText = $Notes
  if (-not [string]::IsNullOrEmpty($Notes) -and $Notes.IndexOfAny([System.IO.Path]::GetInvalidPathChars()) -lt 0 -and (Test-Path -LiteralPath $Notes -PathType Leaf)) {
    $notesText = [System.IO.File]::ReadAllText((Resolve-Path -LiteralPath $Notes).ProviderPath, [System.Text.Encoding]::UTF8)
  }
  if ([string]::IsNullOrWhiteSpace($notesText)) { $notesText = "video-compare Mod by Rafmib $Version" }
  $notesText = $notesText.Trim()

  function Get-PackageInfo([string]$Name) {
    $path = Join-Path $OutDir $Name
    return [ordered]@{ file = $Name; size = (Get-Item -LiteralPath $path).Length; sha256 = (Get-Sha256 $path) }
  }
  $appInfo = Get-PackageInfo $appZipName
  $ffmpegInfo = Get-PackageInfo $ffmpegZipName
  $ffmpegInfo['version'] = $ffmpegVersion
  $update = [ordered]@{
    schema   = 1
    version  = $Version
    released = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    notes    = $notesText
    app      = $appInfo
    ffmpeg   = $ffmpegInfo
  }
  $json = $update | ConvertTo-Json -Depth 5
  [System.IO.File]::WriteAllText((Join-Path $OutDir 'update.json'), $json + "`n", (New-Object System.Text.UTF8Encoding($false)))
  Write-Host $json

  $notesFile = Join-Path $stagingRoot 'release-notes.md'
  [System.IO.File]::WriteAllText($notesFile, $notesText + "`n", (New-Object System.Text.UTF8Encoding($false)))

  # --- summary ----------------------------------------------------------------------------------------------------------------
  Write-Step 'Package contents'
  foreach ($zipName in @($appZipName, $ffmpegZipName, $portableZipName)) {
    Write-Host ("{0} ({1:N0} bytes)" -f $zipName, (Get-Item -LiteralPath (Join-Path $OutDir $zipName)).Length)
    Write-Host ('  ' + ((Get-ZipEntryNames (Join-Path $OutDir $zipName)) -join "`n  "))
  }

  # --- upload (only with -Upload) ----------------------------------------------------------------------------------------------
  $files = @($appZipName, $ffmpegZipName, $portableZipName, $setupName, 'update.json') | ForEach-Object { Join-Path $OutDir $_ }
  if ($Upload) {
    Write-Step "GitHub release $Version on $Repo"
    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if ($null -eq $gh) { throw 'The GitHub CLI (gh) was not found.' }
    $auth = Invoke-Native $gh.Source @('auth', 'status')
    if ($auth.ExitCode -ne 0) { throw 'gh is not logged in (run: gh auth login).' }
    $exists = Invoke-Native $gh.Source @('release', 'view', $Version, '--repo', $Repo)
    if ($exists.ExitCode -eq 0) { throw "A release $Version already exists in $Repo." }
    # A draft first, so the updater (which asks for the latest published release) never sees a release with missing files.
    $create = Invoke-Native $gh.Source @('release', 'create', $Version, '--repo', $Repo, '--draft', '--target', $headSha, '--title', "video-compare-$Version-[Mod-by-Rafmib]", '--notes-file', $notesFile)
    $create.Output | ForEach-Object { Write-Host $_ }
    if ($create.ExitCode -ne 0) { throw 'gh release create failed.' }
    $up = Invoke-Native $gh.Source (@('release', 'upload', $Version, '--repo', $Repo) + $files)
    $up.Output | ForEach-Object { Write-Host $_ }
    if ($up.ExitCode -ne 0) { throw "gh release upload failed: the draft release $Version was left in $Repo, fix it or delete it by hand." }
    $publish = Invoke-Native $gh.Source @('release', 'edit', $Version, '--repo', $Repo, '--draft=false')
    $publish.Output | ForEach-Object { Write-Host $_ }
    if ($publish.ExitCode -ne 0) { throw 'gh release edit (publish) failed: the release is still a draft.' }
    Write-Host "Published: https://github.com/$Repo/releases/tag/$Version"
  } else {
    Write-Host ''
    Write-Host "Dry run: nothing was uploaded. Re-run with -Upload (and the same -OutDir emptied) to publish $Version to $Repo."
  }
} finally {
  if (Test-Path -LiteralPath $stagingRoot) { Remove-Item -LiteralPath $stagingRoot -Recurse -Force }
}

Write-Host ''
Write-Host "Files in ${OutDir}:"
Get-ChildItem -LiteralPath $OutDir -File | ForEach-Object { Write-Host ("  {0}  {1:N0} bytes" -f $_.Name, $_.Length) }
