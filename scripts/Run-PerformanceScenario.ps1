param(
  [ValidateSet("version", "smoke-images", "mini-uhd", "mini-uhd-multi-right", "same-source", "remux-vs-mov", "hdr-vs-mov", "custom")]
  [string]$Scenario = "mini-uhd",

  [string]$RunLabel = "",

  [string]$HeavyRemuxPath = "",

  [string]$HeavyHdr10PlusPath = "",

  [string]$HeavyFullMoviePath = "",

  [string]$CustomLeftPath = "",

  [string]$CustomRightPath = "",

  [string[]]$CustomAdditionalRightPath = @(),

  [int]$DurationSeconds = 15,

  [string]$WindowSize = "640x360",

  [int]$FrameBufferSize = 8,

  [string]$AppPath = "",

  # FFmpeg tree whose bin folder is put on PATH (default: the pinned version of windows_deps.mk, else the newest local tree).
  [string]$FfmpegTree = "",

  [switch]$ExerciseMouseSplit,

  [switch]$ExerciseSeek,

  [switch]$ExerciseRightVideoSwitch,

  [switch]$ExerciseAutoSync,

  [switch]$PauseBeforeExercise,

  [switch]$DisableVideoUploadCache,

  [switch]$DisableTextTextureCache,

  [switch]$DisablePipelineWakeup,

  [switch]$TenBpc,

  [switch]$SubtractionMode,

  [int]$ConvertedFrameQueueSize = 0,

  [int]$ConvertedFramePoolSize = -1,

  [int]$SeekIntervalMilliseconds = 700,

  [int]$AutoRightSwitchIntervalMilliseconds = 0,

  [int]$AutoSyncAfterMilliseconds = 0,

  [ValidateSet("", "responsive", "legacy")]
  [string]$SeekMode = "",

  [ValidateSet("", "keyframe", "hybrid", "exact")]
  [string]$SeekAccuracy = "",

  [string[]]$ExtraArgument = @()
)

$ErrorActionPreference = "Stop"

$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
if ([string]::IsNullOrWhiteSpace($RunLabel)) {
  $RunLabel = Get-Date -Format "yyyyMMdd-HHmmss"
}
if ([string]::IsNullOrWhiteSpace($AppPath)) {
  $AppPath = Join-Path $repoRoot "video-compare.exe"
}
$AppPath = (Resolve-Path $AppPath).Path

function Join-ExistingPath {
  param([string[]]$Paths)

  $existing = New-Object System.Collections.Generic.List[string]
  foreach ($path in $Paths) {
    if (Test-Path -LiteralPath $path) {
      $existing.Add((Resolve-Path $path).Path)
    }
  }

  return [string]::Join(";", $existing)
}

function Assert-InputFile {
  param([string]$Path)

  if ([string]::IsNullOrWhiteSpace($Path) -or !(Test-Path -LiteralPath $Path)) {
    throw "Missing input file: '$Path' (pass -HeavyRemuxPath, -HeavyHdr10PlusPath and -HeavyFullMoviePath for this scenario)"
  }
}

function Convert-ToSafeName {
  param([string]$Name)

  return ($Name -replace "[^A-Za-z0-9_.-]+", "_").Trim("_")
}

function Join-ProcessArguments {
  param([string[]]$Arguments)

  $quoted = foreach ($argument in $Arguments) {
    $arg = [string]$argument
    if ($arg -match '[\s"]') {
      '"' + ($arg -replace '"', '\"') + '"'
    } else {
      $arg
    }
  }

  return [string]::Join(" ", $quoted)
}

function Get-LastMetric {
  param(
    [object[]]$Rows,
    [string]$Name
  )

  $matches = @($Rows | Where-Object { $_.name -eq $Name })
  if ($matches.Count -eq 0) {
    return $null
  }

  $last = $matches | Select-Object -Last 1
  return [PSCustomObject]@{
    name = $Name
    events = $matches.Count
    value = $last.value
    unit = $last.unit
  }
}

function Get-SampleMetric {
  param(
    [object[]]$Rows,
    [string]$Name
  )

  $matches = @($Rows | Where-Object { $_.name -eq $Name -and $_.type -eq "sample" })
  if ($matches.Count -eq 0) {
    return $null
  }

  $values = @($matches | ForEach-Object { [double]::Parse($_.value, [Globalization.CultureInfo]::InvariantCulture) })
  $avg = ($values | Measure-Object -Average).Average
  $max = ($values | Measure-Object -Maximum).Maximum
  $last = $matches | Select-Object -Last 1

  return [PSCustomObject]@{
    name = $Name
    events = $matches.Count
    value = [math]::Round($avg, 2)
    max = [math]::Round($max, 2)
    unit = $last.unit
  }
}

function Initialize-MouseExerciseApi {
  if ("VideoComparePerfRunner.NativeMethods" -as [type]) {
    return
  }

  Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

namespace VideoComparePerfRunner {
  public struct RECT {
    public int Left;
    public int Top;
    public int Right;
    public int Bottom;
  }

  public static class NativeMethods {
    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int X, int Y);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, UIntPtr dwExtraInfo);
  }
}
"@
}

function Invoke-MouseSplitExercise {
  param(
    [System.Diagnostics.Process]$Process,
    [datetime]$EndTime,
    [bool]$PausePlayback
  )

  Initialize-MouseExerciseApi

  $windowHandle = [IntPtr]::Zero
  $waitUntil = (Get-Date).AddSeconds(5)
  while ($windowHandle -eq [IntPtr]::Zero -and (Get-Date) -lt $waitUntil -and !$Process.HasExited) {
    Start-Sleep -Milliseconds 100
    $Process.Refresh()
    $windowHandle = $Process.MainWindowHandle
  }

  if ($windowHandle -eq [IntPtr]::Zero) {
    Write-Warning "Could not find the video-compare window for mouse exercise."
    while ((Get-Date) -lt $EndTime -and !$Process.HasExited) {
      Start-Sleep -Milliseconds 250
    }
    return
  }

  if ($PausePlayback) {
    Start-Sleep -Seconds 2
    if (!$Process.HasExited) {
      $pauseRect = New-Object VideoComparePerfRunner.RECT
      [void][VideoComparePerfRunner.NativeMethods]::GetWindowRect($windowHandle, [ref]$pauseRect)
      $pauseX = $pauseRect.Left + 34
      $pauseY = $pauseRect.Bottom - 52
      [void][VideoComparePerfRunner.NativeMethods]::SetCursorPos($pauseX, $pauseY)
      Start-Sleep -Milliseconds 100
      [VideoComparePerfRunner.NativeMethods]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
      [VideoComparePerfRunner.NativeMethods]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)

      [void][VideoComparePerfRunner.NativeMethods]::SetForegroundWindow($windowHandle)
      Start-Sleep -Milliseconds 150
      [void][VideoComparePerfRunner.NativeMethods]::PostMessage($windowHandle, 0x0100, [IntPtr]0x20, [IntPtr]::Zero)
      [void][VideoComparePerfRunner.NativeMethods]::PostMessage($windowHandle, 0x0101, [IntPtr]0x20, [IntPtr]::Zero)
      [VideoComparePerfRunner.NativeMethods]::keybd_event(0x20, 0, 0, [UIntPtr]::Zero)
      [VideoComparePerfRunner.NativeMethods]::keybd_event(0x20, 0, 2, [UIntPtr]::Zero)
      Start-Sleep -Milliseconds 250
    }
  }

  $step = 0
  while ((Get-Date) -lt $EndTime -and !$Process.HasExited) {
    $rect = New-Object VideoComparePerfRunner.RECT
    [void][VideoComparePerfRunner.NativeMethods]::GetWindowRect($windowHandle, [ref]$rect)

    $width = [math]::Max(1, $rect.Right - $rect.Left)
    $height = [math]::Max(1, $rect.Bottom - $rect.Top)
    $usableWidth = [math]::Max(1, $width - 80)
    $phase = $step % 80
    if ($phase -lt 40) {
      $fraction = $phase / 39.0
    } else {
      $fraction = (79 - $phase) / 39.0
    }

    $x = $rect.Left + 40 + [int]([math]::Round($usableWidth * $fraction))
    $y = $rect.Top + [int]([math]::Round($height * 0.45))
    [void][VideoComparePerfRunner.NativeMethods]::SetCursorPos($x, $y)
    $step++
    Start-Sleep -Milliseconds 80
  }
}

function Get-AppWindowHandle {
  param([System.Diagnostics.Process]$Process)

  $windowHandle = [IntPtr]::Zero
  $waitUntil = (Get-Date).AddSeconds(5)
  while ($windowHandle -eq [IntPtr]::Zero -and (Get-Date) -lt $waitUntil -and !$Process.HasExited) {
    Start-Sleep -Milliseconds 100
    $Process.Refresh()
    $windowHandle = $Process.MainWindowHandle
  }

  return $windowHandle
}

function Invoke-KeyTap {
  param(
    [IntPtr]$WindowHandle,
    [byte]$VirtualKey
  )

  [void][VideoComparePerfRunner.NativeMethods]::SetForegroundWindow($WindowHandle)
  Start-Sleep -Milliseconds 40
  [void][VideoComparePerfRunner.NativeMethods]::PostMessage($WindowHandle, 0x0100, [IntPtr]$VirtualKey, [IntPtr]::Zero)
  [void][VideoComparePerfRunner.NativeMethods]::PostMessage($WindowHandle, 0x0101, [IntPtr]$VirtualKey, [IntPtr]::Zero)
  [VideoComparePerfRunner.NativeMethods]::keybd_event($VirtualKey, 0, 0, [UIntPtr]::Zero)
  [VideoComparePerfRunner.NativeMethods]::keybd_event($VirtualKey, 0, 2, [UIntPtr]::Zero)
}

function Invoke-SeekExercise {
  param(
    [System.Diagnostics.Process]$Process,
    [datetime]$EndTime,
    [bool]$PausePlayback,
    [int]$IntervalMilliseconds
  )

  Initialize-MouseExerciseApi

  $windowHandle = Get-AppWindowHandle -Process $Process
  if ($windowHandle -eq [IntPtr]::Zero) {
    Write-Warning "Could not find the video-compare window for seek exercise."
    while ((Get-Date) -lt $EndTime -and !$Process.HasExited) {
      Start-Sleep -Milliseconds 250
    }
    return
  }

  if ($PausePlayback) {
    Start-Sleep -Seconds 2
    Invoke-KeyTap -WindowHandle $windowHandle -VirtualKey 0x20
    Start-Sleep -Milliseconds 250
  }

  $keys = @(0x27, 0x27, 0x28, 0x25, 0x26)
  $step = 0
  while ((Get-Date) -lt $EndTime -and !$Process.HasExited) {
    Invoke-KeyTap -WindowHandle $windowHandle -VirtualKey $keys[$step % $keys.Count]
    $step++
    Start-Sleep -Milliseconds ([math]::Max(100, $IntervalMilliseconds))
  }
}

if ([string]::IsNullOrWhiteSpace($FfmpegTree)) {
  $pinned = Select-String -LiteralPath (Join-Path $repoRoot "windows_deps.mk") -Pattern '^GYAN_FFMPEG_VERSION := (\S+)' | Select-Object -First 1
  if ($pinned) {
    $candidate = Join-Path $repoRoot ("ffmpeg-" + $pinned.Matches[0].Groups[1].Value + "-full_build-shared")
    if (Test-Path -LiteralPath $candidate) { $FfmpegTree = $candidate }
  }
  if ([string]::IsNullOrWhiteSpace($FfmpegTree)) {
    $newest = Get-ChildItem -LiteralPath $repoRoot -Directory -Filter "ffmpeg-*-full_build-shared" | Sort-Object Name | Select-Object -Last 1
    if ($newest) { $FfmpegTree = $newest.FullName }
  }
}
$dependencyPath = Join-ExistingPath @(
  (Join-Path $FfmpegTree "bin"),
  (Join-Path $repoRoot "SDL2-devel-2.32.10-mingw\SDL2-2.32.10\x86_64-w64-mingw32\bin"),
  (Join-Path $repoRoot "SDL2_ttf-devel-2.24.0-mingw\SDL2_ttf-2.24.0\x86_64-w64-mingw32\bin"),
  (Join-Path $repoRoot "build-deps\w64devkit\bin")
)
if (![string]::IsNullOrWhiteSpace($dependencyPath)) {
  $env:PATH = "$dependencyPath;$env:PATH"
}

# Inputs of the heavy scenarios (mini-uhd, mini-uhd-multi-right, same-source, remux-vs-mov, hdr-vs-mov): give the files with -HeavyRemuxPath,
# -HeavyHdr10PlusPath and -HeavyFullMoviePath.
$remux = $HeavyRemuxPath
$hdr10Plus = $HeavyHdr10PlusPath
$fullMov = $HeavyFullMoviePath

$args = @("--no-auto-options-file")
switch ($Scenario) {
  "version" {
    $args += @("--version")
    $DurationSeconds = 0
  }
  "smoke-images" {
    $left = Join-Path $repoRoot "docs\images\screenshot_1.jpg"
    $right = Join-Path $repoRoot "docs\images\screenshot_2.jpg"
    Assert-InputFile $left
    Assert-InputFile $right
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $left, $right)
  }
  "mini-uhd" {
    Assert-InputFile $remux
    Assert-InputFile $hdr10Plus
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $remux, $hdr10Plus)
  }
  "mini-uhd-multi-right" {
    Assert-InputFile $remux
    Assert-InputFile $hdr10Plus
    Assert-InputFile $fullMov
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $remux, $hdr10Plus, $fullMov)
  }
  "same-source" {
    Assert-InputFile $remux
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $remux, $remux)
  }
  "remux-vs-mov" {
    Assert-InputFile $remux
    Assert-InputFile $fullMov
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $remux, $fullMov)
  }
  "hdr-vs-mov" {
    Assert-InputFile $hdr10Plus
    Assert-InputFile $fullMov
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $hdr10Plus, $fullMov)
  }
  "custom" {
    if ([string]::IsNullOrWhiteSpace($CustomLeftPath) -or [string]::IsNullOrWhiteSpace($CustomRightPath)) {
      throw "The custom scenario requires -CustomLeftPath and -CustomRightPath."
    }
    Assert-InputFile $CustomLeftPath
    Assert-InputFile $CustomRightPath
    $args += @("--window-size", $WindowSize, "--frame-buffer-size", "$FrameBufferSize", $CustomLeftPath, $CustomRightPath)
    foreach ($path in $CustomAdditionalRightPath) {
      Assert-InputFile $path
      $args += $path
    }
  }
}

$prependedArgs = @()
if (![string]::IsNullOrWhiteSpace($SeekMode)) {
  $prependedArgs += @("--seek-mode", $SeekMode)
}
if (![string]::IsNullOrWhiteSpace($SeekAccuracy)) {
  $prependedArgs += @("--seek-accuracy", $SeekAccuracy)
}
if ($TenBpc) {
  $prependedArgs += "--10-bpc"
}
if ($SubtractionMode) {
  $prependedArgs += "--subtraction-mode"
}
if ($ExtraArgument.Count -gt 0) {
  $prependedArgs += $ExtraArgument
}
if ($prependedArgs.Count -gt 0) {
  $args = @("--no-auto-options-file") + $prependedArgs + @($args | Select-Object -Skip 1)
}

$perfDir = Join-Path $repoRoot "artifacts\perf"
New-Item -ItemType Directory -Path $perfDir -Force | Out-Null
$safeLabel = Convert-ToSafeName $RunLabel
$perfLog = Join-Path $perfDir "$safeLabel-$Scenario.csv"

$effectiveAutoRightSwitchIntervalMilliseconds = $AutoRightSwitchIntervalMilliseconds
if ($ExerciseRightVideoSwitch -and $effectiveAutoRightSwitchIntervalMilliseconds -le 0) {
  $effectiveAutoRightSwitchIntervalMilliseconds = [math]::Max(250, $SeekIntervalMilliseconds)
}
$effectiveAutoSyncAfterMilliseconds = $AutoSyncAfterMilliseconds
if ($ExerciseAutoSync -and $effectiveAutoSyncAfterMilliseconds -le 0) {
  $effectiveAutoSyncAfterMilliseconds = 1500
}

$env:VIDEO_COMPARE_PERF_LOG = $perfLog
$env:VIDEO_COMPARE_PERF_SUMMARY = "1"
if ($DisableVideoUploadCache) {
  $env:VIDEO_COMPARE_DISABLE_VIDEO_UPLOAD_CACHE = "1"
} else {
  Remove-Item Env:VIDEO_COMPARE_DISABLE_VIDEO_UPLOAD_CACHE -ErrorAction SilentlyContinue
}
if ($DisableTextTextureCache) {
  $env:VIDEO_COMPARE_DISABLE_TEXT_TEXTURE_CACHE = "1"
} else {
  Remove-Item Env:VIDEO_COMPARE_DISABLE_TEXT_TEXTURE_CACHE -ErrorAction SilentlyContinue
}
if ($DisablePipelineWakeup) {
  $env:VIDEO_COMPARE_DISABLE_PIPELINE_WAKEUP = "1"
} else {
  Remove-Item Env:VIDEO_COMPARE_DISABLE_PIPELINE_WAKEUP -ErrorAction SilentlyContinue
}
if ($ConvertedFrameQueueSize -gt 0) {
  $env:VIDEO_COMPARE_CONVERTED_FRAME_QUEUE_SIZE = "$ConvertedFrameQueueSize"
} else {
  Remove-Item Env:VIDEO_COMPARE_CONVERTED_FRAME_QUEUE_SIZE -ErrorAction SilentlyContinue
}
if ($ConvertedFramePoolSize -ge 0) {
  $env:VIDEO_COMPARE_CONVERTED_FRAME_POOL_SIZE = "$ConvertedFramePoolSize"
} else {
  Remove-Item Env:VIDEO_COMPARE_CONVERTED_FRAME_POOL_SIZE -ErrorAction SilentlyContinue
}
if ($effectiveAutoRightSwitchIntervalMilliseconds -gt 0) {
  $env:VIDEO_COMPARE_PERF_AUTO_RIGHT_SWITCH_MS = "$effectiveAutoRightSwitchIntervalMilliseconds"
} else {
  Remove-Item Env:VIDEO_COMPARE_PERF_AUTO_RIGHT_SWITCH_MS -ErrorAction SilentlyContinue
}
if ($effectiveAutoSyncAfterMilliseconds -gt 0) {
  $env:VIDEO_COMPARE_PERF_AUTO_SYNC_AFTER_MS = "$effectiveAutoSyncAfterMilliseconds"
} else {
  Remove-Item Env:VIDEO_COMPARE_PERF_AUTO_SYNC_AFTER_MS -ErrorAction SilentlyContinue
}

Write-Host "Scenario: $Scenario"
Write-Host "Output:   $perfLog"
Write-Host "App:      $AppPath"
Write-Host "Video upload cache: $(if ($DisableVideoUploadCache) { 'disabled' } else { 'enabled' })"
Write-Host "Text cache: $(if ($DisableTextTextureCache) { 'disabled' } else { 'enabled' })"
Write-Host "Pipeline wakeup: $(if ($DisablePipelineWakeup) { 'disabled' } else { 'enabled' })"
Write-Host "Converted queue: $(if ($ConvertedFrameQueueSize -gt 0) { $ConvertedFrameQueueSize } else { 'default' })"
Write-Host "Converted pool: $(if ($ConvertedFramePoolSize -ge 0) { $ConvertedFramePoolSize } else { 'default' })"
Write-Host "Seek mode: $(if (![string]::IsNullOrWhiteSpace($SeekMode)) { $SeekMode } else { 'default' })"
Write-Host "Seek accuracy: $(if (![string]::IsNullOrWhiteSpace($SeekAccuracy)) { $SeekAccuracy } else { 'default' })"
Write-Host "Bit depth: $(if ($TenBpc) { '10 bpc' } else { 'default' })"
Write-Host "Subtraction mode: $(if ($SubtractionMode) { 'enabled' } else { 'default' })"
$autoRightSwitchStatus = if ($effectiveAutoRightSwitchIntervalMilliseconds -gt 0) { "$effectiveAutoRightSwitchIntervalMilliseconds ms" } else { "disabled" }
Write-Host "Auto right switch: $autoRightSwitchStatus"
$autoSyncStatus = if ($effectiveAutoSyncAfterMilliseconds -gt 0) { "$effectiveAutoSyncAfterMilliseconds ms" } else { "disabled" }
Write-Host "Auto sync trigger: $autoSyncStatus"

if ($Scenario -eq "version") {
  & $AppPath @args
  if ($LASTEXITCODE -ne 0) {
    throw "video-compare exited with code $LASTEXITCODE"
  }
} else {
  $argumentString = Join-ProcessArguments -Arguments $args
  $process = Start-Process -FilePath $AppPath -ArgumentList $argumentString -WorkingDirectory $repoRoot -PassThru
  $endTime = (Get-Date).AddSeconds([math]::Max(1, $DurationSeconds))
  if ($ExerciseSeek) {
    Invoke-SeekExercise -Process $process -EndTime $endTime -PausePlayback:$PauseBeforeExercise -IntervalMilliseconds $SeekIntervalMilliseconds
  } elseif ($ExerciseRightVideoSwitch -or $ExerciseAutoSync) {
    while ((Get-Date) -lt $endTime -and !$process.HasExited) {
      Start-Sleep -Milliseconds 250
    }
  } elseif ($ExerciseMouseSplit) {
    Invoke-MouseSplitExercise -Process $process -EndTime $endTime -PausePlayback:$PauseBeforeExercise
  } else {
    while ((Get-Date) -lt $endTime -and !$process.HasExited) {
      Start-Sleep -Milliseconds 250
    }
  }

  if (!$process.HasExited) {
    [void]$process.CloseMainWindow()
  }

  $deadline = (Get-Date).AddSeconds(10)
  while (!$process.HasExited -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 250
  }

  if (!$process.HasExited) {
    Stop-Process -Id $process.Id
    Write-Warning "Process did not close in time and was stopped; the CSV may miss shutdown samples."
  }
}

if (!(Test-Path -LiteralPath $perfLog)) {
  throw "Performance log was not created: $perfLog"
}

$rows = Import-Csv $perfLog
$metricNames = @(
  "display.text_texture_cache_hits",
  "display.text_texture_cache_misses",
  "display.text_texture_cache_evictions",
  "display.text_texture_cache_disabled_creates",
  "display.surface_texture_creates",
  "display.video_texture_updates",
  "display.video_texture_upload_skipped_left",
  "display.video_texture_upload_skipped_right",
  "display.video_texture_upload_delta_left",
  "display.video_texture_upload_delta_right",
  "display.refresh_presented",
  "display.refresh_skipped_no_change",
  "display.active_right_video_switches",
  "display.active_right_video_index",
  "display.perf_auto_sync_requested",
  "pipeline.single_decoder_mode",
  "pipeline.single_decoder_mode.entered",
  "pipeline.single_decoder_mode.left",
  "pipeline.wait.demux_seek.signaled",
  "pipeline.wait.demux_seek.timeout",
  "pipeline.wait.demux_idle.signaled",
  "pipeline.wait.demux_idle.timeout",
  "pipeline.wait.decode_idle.signaled",
  "pipeline.wait.decode_idle.timeout",
  "pipeline.wait.filter_idle.signaled",
  "pipeline.wait.filter_idle.timeout",
  "pipeline.wait.convert_idle.signaled",
  "pipeline.wait.convert_idle.timeout",
  "pipeline.wait.seek_drain.signaled",
  "pipeline.wait.seek_drain.timeout",
  "pipeline.wait.seek_drain.disabled_sleep",
  "pipeline.wait.demux_seek.disabled_sleep",
  "pipeline.wait.demux_idle.disabled_sleep",
  "pipeline.wait.decode_idle.disabled_sleep",
  "pipeline.wait.filter_idle.disabled_sleep",
  "pipeline.wait.convert_idle.disabled_sleep",
  "pipeline.LEFT.converted_frame_alloc_count",
  "pipeline.RIGHT.converted_frame_alloc_count",
  "pipeline.LEFT.converted_frame_pool.hits",
  "pipeline.RIGHT.converted_frame_pool.hits",
  "pipeline.LEFT.converted_frame_pool.misses",
  "pipeline.RIGHT.converted_frame_pool.misses",
  "pipeline.LEFT.converted_frame_pool.returns",
  "pipeline.RIGHT.converted_frame_pool.returns",
  "pipeline.LEFT.converted_frame_pool.drops",
  "pipeline.RIGHT.converted_frame_pool.drops",
  "memory.working_set_bytes",
  "memory.private_bytes",
  "memory.peak_working_set_bytes",
  "autosync.coarse_left_samples",
  "autosync.fine_left_samples",
  "autosync.local_coarse_right_samples",
  "autosync.local_fine_right_samples",
  "autosync.wide_coarse_right_samples",
  "autosync.wide_fine_right_samples",
  "autosync.local.accepted",
  "autosync.wide_fallbacks",
  "autosync.wide_coarse_right.reused_local",
  "autosync.wide_coarse_right.reused_samples",
  "autosync.wide_coarse_right_samples",
  "autosync.decoder.configured_attempts",
  "autosync.decoder.hardware_collections",
  "autosync.decoder.configured_software_collections",
  "autosync.decoder.software_fallbacks",
  "autosync.decoder.default_software_collections",
  "display.auto_sync.playback_was_active",
  "display.auto_sync.playback_paused",
  "autosync.analysis_left_pts_us",
  "autosync.analysis_anchor_advanced",
  "autosync.duration_hint_us",
  "autosync.duration_hint_delta_us",
  "autosync.duration_hint_match_strong",
  "autosync.duration_hint_trustworthy",
  "autosync.duration_hint.accepted",
  "autosync.result.valid",
  "autosync.result.refined",
  "autosync.result.duration_hint_accepted",
  "autosync.result.local_search_accepted",
  "autosync.result.wide_search_used",
  "autosync.result.score",
  "autosync.result.confidence_gap",
  "autosync.result.right_time_shift_us",
  "autosync.result.left_samples",
  "autosync.result.right_samples",
  "autosync.result.ignored_active_right_changed",
  "autosync.result.exception",
  "scope.histogram.jobs_submitted",
  "scope.vectorscope.jobs_submitted",
  "scope.waveform.jobs_submitted"
)
$sampleNames = @(
  "display.possibly_refresh_us",
  "display.update_difference_us",
  "display.diff_p99_us",
  "display.diff_process_us",
  "display.video_texture_update_bytes",
  "display.temporary_text_texture_bytes",
  "compare.loop_us",
  "seek.total_us",
  "pipeline.wait.demux_seek_us",
  "pipeline.wait.demux_idle_us",
  "pipeline.wait.decode_idle_us",
  "pipeline.wait.filter_idle_us",
  "pipeline.wait.convert_idle_us",
  "pipeline.wait.seek_drain_us",
  "autosync.coarse_left_collect_us",
  "autosync.fine_left_collect_us",
  "autosync.hint_fine_right_collect_us",
  "autosync.hint_fine_right_match_us",
  "autosync.local_coarse_right_collect_us",
  "autosync.local_coarse_right_match_us",
  "autosync.local_fine_right_collect_us",
  "autosync.local_fine_right_match_us",
  "autosync.wide_coarse_right_collect_us",
  "autosync.wide_coarse_right_match_us",
  "autosync.wide_fine_right_collect_us",
  "autosync.wide_fine_right_match_us",
  "scope.submit_jobs_us",
  "scope.wait_all_us",
  "scope.render_all_us",
  "scope.histogram.prepare_us",
  "scope.vectorscope.prepare_us",
  "scope.waveform.prepare_us",
  "pipeline.LEFT.converted_frame_alloc_bytes",
  "pipeline.RIGHT.converted_frame_alloc_bytes",
  "pipeline.LEFT.format_convert_us",
  "pipeline.RIGHT.format_convert_us"
)

$summary = New-Object System.Collections.Generic.List[object]
foreach ($name in $metricNames) {
  $metric = Get-LastMetric -Rows $rows -Name $name
  if ($null -ne $metric) {
    $summary.Add($metric)
  }
}
foreach ($name in $sampleNames) {
  $metric = Get-SampleMetric -Rows $rows -Name $name
  if ($null -ne $metric) {
    $summary.Add($metric)
  }
}

$summary | Format-Table -AutoSize
