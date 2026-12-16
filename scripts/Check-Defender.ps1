<#
.SYNOPSIS
  Scans executables with Microsoft Defender (a custom scan of each file, no remediation) and exits non-zero when one is flagged or missing.

.DESCRIPTION
  For each path, runs MpCmdRun.exe -Scan -ScanType 3 -File <path> -DisableRemediation and prints "clean" or "FLAGGED" per file.
  A file that is missing counts as flagged: real-time protection may quarantine a flagged file as soon as it is written, which is expected.
  Run it on the final stripped executables before publishing them. It never changes Defender settings or adds exclusions.

.EXAMPLE
  powershell -NoProfile -File scripts\Check-Defender.ps1 video-compare.exe video-compare-shell.exe
#>
param(
  [Parameter(Mandatory = $true, ValueFromRemainingArguments = $true)]
  [string[]]$Path
)

$ErrorActionPreference = 'Stop'
$mpCmdRun = Join-Path $env:ProgramFiles 'Windows Defender\MpCmdRun.exe'
if (-not (Test-Path -LiteralPath $mpCmdRun)) {
  Write-Host "MpCmdRun.exe not found: $mpCmdRun"
  exit 2
}

$failed = 0
foreach ($item in $Path) {
  if (-not (Test-Path -LiteralPath $item -PathType Leaf)) {
    Write-Host "FLAGGED (missing, possibly quarantined): $item"
    $failed++
    continue
  }
  $full = (Resolve-Path -LiteralPath $item).ProviderPath
  $output = & $mpCmdRun -Scan -ScanType 3 -File $full -DisableRemediation 2>&1 | Out-String
  $code = $LASTEXITCODE
  # Exit code 0 is a clean scan, 2 is "threats found". The file may also have been quarantined while it was scanned.
  if ($code -eq 0 -and (Test-Path -LiteralPath $full -PathType Leaf) -and $output -notmatch 'found\s+[1-9]\d*\s+threat') {
    Write-Host "clean: $full"
  } else {
    Write-Host "FLAGGED (MpCmdRun exit code $code): $full"
    ($output -split "`r?`n" | Where-Object { $_ -match 'Threat|found|Scan' }) | ForEach-Object { Write-Host "  $_" }
    $failed++
  }
}

if ($failed -gt 0) {
  Write-Host "$failed file(s) flagged or missing"
  exit 1
}
Write-Host 'all files clean'
exit 0
