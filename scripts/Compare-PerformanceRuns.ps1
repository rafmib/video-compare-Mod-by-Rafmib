param(
  [Parameter(Mandatory = $true)]
  [string]$Before,

  [Parameter(Mandatory = $true)]
  [string]$After,

  [string[]]$Metric = @(),

  [switch]$IncludeEvents
)

$ErrorActionPreference = "Stop"
$culture = [Globalization.CultureInfo]::InvariantCulture

function Convert-ToDouble {
  param([string]$Value)
  return [double]::Parse($Value, $culture)
}

function Get-Percentile {
  param(
    [double[]]$Values,
    [double]$Percentile
  )

  if ($Values.Count -eq 0) {
    return $null
  }

  $sorted = @($Values | Sort-Object)
  if ($sorted.Count -eq 1) {
    return $sorted[0]
  }

  $rank = ($Percentile / 100.0) * ($sorted.Count - 1)
  $low = [math]::Floor($rank)
  $high = [math]::Ceiling($rank)
  if ($low -eq $high) {
    return $sorted[$low]
  }

  $weight = $rank - $low
  return ($sorted[$low] * (1.0 - $weight)) + ($sorted[$high] * $weight)
}

function Get-SeriesSummary {
  param(
    [object[]]$Rows,
    [string]$Name
  )

  $matches = @($Rows | Where-Object { $_.name -eq $Name })
  if ($matches.Count -eq 0) {
    return @()
  }

  $sampleMatches = @($matches | Where-Object { $_.type -eq "sample" })
  if ($sampleMatches.Count -gt 0) {
    $values = @($sampleMatches | ForEach-Object { Convert-ToDouble $_.value })
    $avg = ($values | Measure-Object -Average).Average
    $p95 = Get-Percentile -Values $values -Percentile 95
    $max = ($values | Measure-Object -Maximum).Maximum
    $unit = ($sampleMatches | Select-Object -Last 1).unit

    return @(
      [PSCustomObject]@{ Name = "$Name avg"; Value = $avg; Unit = $unit; Events = $sampleMatches.Count; Kind = "sample_avg" },
      [PSCustomObject]@{ Name = "$Name p95"; Value = $p95; Unit = $unit; Events = $sampleMatches.Count; Kind = "sample_p95" },
      [PSCustomObject]@{ Name = "$Name max"; Value = $max; Unit = $unit; Events = $sampleMatches.Count; Kind = "sample_max" }
    )
  }

  $last = $matches | Select-Object -Last 1
  return @([PSCustomObject]@{
      Name = $Name
      Value = Convert-ToDouble $last.value
      Unit = $last.unit
      Events = $matches.Count
      Kind = $last.type
    })
}

function Format-Number {
  param([double]$Value)

  if ([math]::Abs($Value) -ge 1000) {
    return $Value.ToString("N2", $culture)
  }
  return $Value.ToString("0.##", $culture)
}

$beforePath = (Resolve-Path $Before).Path
$afterPath = (Resolve-Path $After).Path

$beforeRows = @(Import-Csv $beforePath)
$afterRows = @(Import-Csv $afterPath)

if ($Metric.Count -eq 0) {
  $Metric = @(
    "display.video_texture_updates",
    "display.video_texture_update_bytes",
    "display.video_texture_upload_skipped_left",
    "display.video_texture_upload_skipped_right",
    "display.video_texture_upload_delta_left",
    "display.video_texture_upload_delta_right",
    "display.refresh_presented",
    "display.refresh_skipped_no_change",
    "display.active_right_video_switches",
    "display.perf_auto_sync_requested",
    "pipeline.single_decoder_mode",
    "display.possibly_refresh_us",
    "display.surface_texture_creates",
    "display.text_texture_cache_hits",
    "display.text_texture_cache_misses",
    "display.text_texture_cache_evictions",
    "display.text_texture_cache_disabled_creates",
    "display.temporary_text_texture_bytes",
    "display.update_difference_us",
    "display.diff_p99_us",
    "display.diff_process_us",
    "compare.loop_us",
    "pipeline.LEFT.converted_frame_alloc_count",
    "pipeline.RIGHT.converted_frame_alloc_count",
    "pipeline.LEFT.converted_frame_alloc_bytes",
    "pipeline.RIGHT.converted_frame_alloc_bytes",
    "pipeline.LEFT.converted_frame_pool.hits",
    "pipeline.RIGHT.converted_frame_pool.hits",
    "pipeline.LEFT.converted_frame_pool.misses",
    "pipeline.RIGHT.converted_frame_pool.misses",
    "pipeline.LEFT.converted_frame_pool.returns",
    "pipeline.RIGHT.converted_frame_pool.returns",
    "seek.drain_us",
    "seek.preview_wait_us",
    "pipeline.wait.seek_drain.signaled",
    "pipeline.wait.seek_drain.timeout",
    "pipeline.wait.seek_drain.disabled_sleep",
    "pipeline.wait.demux_seek.signaled",
    "pipeline.wait.demux_seek.timeout",
    "pipeline.wait.demux_seek.disabled_sleep",
    "pipeline.wait.seek_drain_us",
    "autosync.coarse_left_samples",
    "autosync.fine_left_samples",
    "autosync.local_coarse_right_samples",
    "autosync.local_fine_right_samples",
    "autosync.wide_coarse_right_samples",
    "autosync.wide_fine_right_samples",
    "autosync.local.accepted",
    "autosync.wide_fallbacks",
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
    "scope.histogram.jobs_submitted",
    "scope.vectorscope.jobs_submitted",
    "scope.waveform.jobs_submitted",
    "scope.submit_jobs_us",
    "scope.wait_all_us",
    "scope.render_all_us",
    "scope.histogram.prepare_us",
    "scope.vectorscope.prepare_us",
    "scope.waveform.prepare_us",
    "memory.working_set_bytes",
    "memory.private_bytes",
    "memory.peak_working_set_bytes"
  )
}

$beforeSummaries = @{}
$afterSummaries = @{}

foreach ($name in $Metric) {
  foreach ($summary in @(Get-SeriesSummary -Rows $beforeRows -Name $name)) {
    $beforeSummaries[$summary.Name] = $summary
  }
  foreach ($summary in @(Get-SeriesSummary -Rows $afterRows -Name $name)) {
    $afterSummaries[$summary.Name] = $summary
  }
}

$orderedNames = New-Object System.Collections.Generic.List[string]
foreach ($name in $Metric) {
  $expanded = @($beforeSummaries.Keys + $afterSummaries.Keys | Where-Object { $_ -eq $name -or $_ -like "$name *" } | Sort-Object)
  foreach ($expandedName in $expanded) {
    if (!$orderedNames.Contains($expandedName)) {
      $orderedNames.Add($expandedName)
    }
  }
}

$rows = New-Object System.Collections.Generic.List[object]
foreach ($name in $orderedNames) {
  if (!$beforeSummaries.ContainsKey($name) -or !$afterSummaries.ContainsKey($name)) {
    continue
  }

  $beforeSummary = $beforeSummaries[$name]
  $afterSummary = $afterSummaries[$name]
  $delta = $afterSummary.Value - $beforeSummary.Value
  $deltaPercent = if ([math]::Abs($beforeSummary.Value) -gt 0.0000001) { ($delta / $beforeSummary.Value) * 100.0 } else { $null }

  $row = [ordered]@{
      Metric = $name
      Before = Format-Number $beforeSummary.Value
      After = Format-Number $afterSummary.Value
      Delta = Format-Number $delta
      DeltaPercent = if ($null -eq $deltaPercent) { "" } else { $deltaPercent.ToString("+0.##;-0.##;0", $culture) + "%" }
      Unit = if (![string]::IsNullOrWhiteSpace($afterSummary.Unit)) { $afterSummary.Unit } else { $beforeSummary.Unit }
    }
  if ($IncludeEvents) {
    $row.BeforeEvents = $beforeSummary.Events
    $row.AfterEvents = $afterSummary.Events
  }
  $rows.Add([PSCustomObject]$row)
}

Write-Host "Before: $beforePath"
Write-Host "After:  $afterPath"
Write-Host ""

if ($rows.Count -eq 0) {
  Write-Warning "No matching metrics were found in both files."
} else {
  $rows | Format-Table -AutoSize
}
