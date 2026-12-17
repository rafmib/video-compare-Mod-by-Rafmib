<#
.SYNOPSIS
  End-to-end test of video-compare-shell.exe with a stand-in for video-compare.exe, all in a scratch folder.

.DESCRIPTION
  Copies the launcher next to a tiny stub program named video-compare.exe (tests/launcher_stub_program.cpp) that logs its arguments, then
  runs the four --explorer-* commands through the launcher with the test hook VIDEO_COMPARE_SHELL_TEST_DIR (a scratch spool folder, a
  test mutex name, a scratch left reference, messages written to a file, the file dialog answered from a file): no message box, no
  dialog, and nothing is written in the real settings folder. Checks that several launcher processes started a few milliseconds apart
  start the program ONCE, with every file in natural order.

.EXAMPLE
  powershell -NoProfile -File scripts\Test-ShellLauncher.ps1 -Scratch scratch-folder
#>
param(
  [Parameter(Mandatory = $true)][string]$Scratch,
  [string]$Launcher = 'video-compare-shell.exe',
  [string]$Compiler = 'build-deps\w64devkit\bin\g++.exe'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$failures = 0
function Check($condition, [string]$what) {
  if (@($condition).Count -gt 0 -and [bool](@($condition)[0])) { Write-Host "ok:   $what" } else { Write-Host "FAIL: $what"; $script:failures++ }
}

$Scratch = [System.IO.Path]::GetFullPath($Scratch)
$bin = Join-Path $Scratch 'bin'
$work = Join-Path $Scratch 'work'
if ((Test-Path -LiteralPath $Scratch) -and (Get-ChildItem -LiteralPath $Scratch -Force | Measure-Object).Count -gt 0) { throw "The scratch folder must not exist or must be empty: $Scratch" }
New-Item -ItemType Directory -Force $bin, $work | Out-Null

Copy-Item -LiteralPath (Join-Path $repo $Launcher) (Join-Path $bin 'video-compare-shell.exe')
$env:PATH = (Split-Path -Parent (Join-Path $repo $Compiler)) + ';' + $env:PATH
function Compile-Stub {
  & (Join-Path $repo $Compiler) -O1 -static -o (Join-Path $bin 'video-compare.exe') (Join-Path $repo 'tests\launcher_stub_program.cpp')
  if ($LASTEXITCODE -ne 0) { throw 'cannot build the stub program' }
}
Compile-Stub

$log = Join-Path $work 'starts.log'
$messages = Join-Path $work 'messages.txt'
$env:VIDEO_COMPARE_SHELL_TEST_DIR = $work
$env:VIDEO_COMPARE_STUB_LOG = $log
$shell = Join-Path $bin 'video-compare-shell.exe'

function Start-Shell([string[]]$arguments) {
  # No -Wait: it would also wait for the program the launcher started.
  if (@($arguments).Count -eq 0) { return Start-Process -FilePath $shell -PassThru -WindowStyle Hidden }
  Start-Process -FilePath $shell -ArgumentList $arguments -PassThru -WindowStyle Hidden
}
function Read-Lines([string]$path) {
  if (Test-Path -LiteralPath $path) { @(Get-Content -LiteralPath $path -Encoding UTF8) } else { @() }
}
function Wait-All($processes) {
  foreach ($p in $processes) { if (-not $p.WaitForExit(15000)) { $p.Kill() } }
  Start-Sleep -Milliseconds 800   # the stub writes its line a moment after the launcher exited
}
function Quote([string]$text) { '"' + $text + '"' }

# 1. Four launchers 50 ms apart (the Explorer starts one process per selected file): ONE start, natural order.
$files = @('D:\v\Show S01E10.mkv', 'D:\v\Show S01E2.mkv', "D:\v\caf$([char]0xE9) S01E3.mkv", 'D:\v\Show S01E1.mkv')
$processes = @()
$timer = [Diagnostics.Stopwatch]::StartNew()
foreach ($f in $files) { $processes += Start-Shell @('--explorer-add', (Quote $f)); Start-Sleep -Milliseconds 50 }
Wait-All $processes
$lines = @(Read-Lines $log)
Write-Host ("launcher run took {0} ms" -f $timer.ElapsedMilliseconds)
Check ($lines.Count -eq 1) "four --explorer-add processes start the program once (got $($lines.Count) start line(s))"
$expected = 'start | D:\v\caf' + [char]0xE9 + ' S01E3.mkv | D:\v\Show S01E1.mkv | D:\v\Show S01E2.mkv | D:\v\Show S01E10.mkv'
if ($lines.Count -ge 1) { Check ($lines[0] -eq $expected) "the files are in natural order, first on the left: $($lines[0])" }
Check ((Get-ChildItem (Join-Path $work 'spool') -ErrorAction SilentlyContinue | Measure-Object).Count -eq 0) 'the spool folder is empty afterwards'
Check (-not (Test-Path $messages)) 'no message for a selection of several files'

# 2. A single file: the message, no start.
Remove-Item $log -ErrorAction SilentlyContinue
Wait-All @(Start-Shell @('--explorer-add', (Quote 'D:\v\only.mkv')))
Check (-not (Test-Path $log)) 'one file starts nothing'
Check (@(Read-Lines $messages) -contains 'INFO: Select two or more videos, or use Set as left reference.') 'one file shows the "Select two or more videos" message'
Remove-Item $messages -ErrorAction SilentlyContinue

# 3. Left reference across folders, then without a reference.
Wait-All @(Start-Shell @('--explorer-compare-with-left', (Quote 'E:\b\R.mkv')))
Check (@(Read-Lines $messages) -contains 'INFO: Choose a left reference first with Set as left reference.') 'compare with left without a reference shows the message'
Remove-Item $messages -ErrorAction SilentlyContinue
$leftFile = Join-Path $work 'Left Clip.mkv'
Set-Content -LiteralPath $leftFile -Value 'x'
Wait-All @(Start-Shell @('--explorer-set-left', (Quote $leftFile)))
Check (Test-Path (Join-Path $work 'left-reference.txt')) 'set as left reference wrote left-reference.txt in the scratch folder'
Check (-not (Test-Path $log)) 'set as left reference starts nothing'
Wait-All @(Start-Shell @('--explorer-compare-with-left', (Quote 'E:\b\R 2.mkv')))
$lines = @(Read-Lines $log)
Check ($lines.Count -eq 1 -and $lines[0] -eq "start | $leftFile | E:\b\R 2.mkv") "compare with left reference: one start, reference on the left ($($lines -join ' / '))"
Remove-Item $log -ErrorAction SilentlyContinue

# 4. Compare with...: cancelled, then a chosen file.
Wait-All @(Start-Shell @('--explorer-compare-with', (Quote 'E:\b\R.mkv')))
Check (-not (Test-Path $log)) 'compare with, cancelled: nothing starts'
Set-Content -LiteralPath (Join-Path $work 'pick.txt') -Value 'G:\c\Chosen.mkv'
Wait-All @(Start-Shell @('--explorer-compare-with', (Quote 'E:\b\R.mkv')))
$lines = @(Read-Lines $log)
Check ($lines.Count -eq 1 -and $lines[0] -eq 'start | G:\c\Chosen.mkv | E:\b\R.mkv') "compare with: chosen file on the left ($($lines -join ' / '))"
Remove-Item $log -ErrorAction SilentlyContinue

# 5. video-compare.exe missing next to the launcher: an error message, no start.
Remove-Item (Join-Path $bin 'video-compare.exe')
Remove-Item $messages -ErrorAction SilentlyContinue
Wait-All @(Start-Shell @('--explorer-compare-with-left', (Quote 'E:\b\R.mkv')))
Check (@(Read-Lines $messages) -match '^ERROR: video-compare.exe was not found') 'a missing video-compare.exe is reported'

# 6. Started without an --explorer-* option (the Start menu shortcut): the file dialog, answered here from pick-videos.txt.
#    The stub program is back in place for these scenarios.
Compile-Stub
Remove-Item $messages, $log -ErrorAction SilentlyContinue
$pickFile = Join-Path $work 'pick-videos.txt'
Wait-All @(Start-Shell @())
Check (-not (Test-Path $log) -and -not (Test-Path $messages)) 'no --explorer-* option, dialog cancelled (no pick-videos.txt): nothing starts, nothing is shown'
Set-Content -LiteralPath $pickFile -Value @('D:\v\Show S01E10.mkv', 'D:\v\Show S01E2.mkv', 'D:\v\Show S01E1.mkv') -Encoding UTF8
Wait-All @(Start-Shell @())
$lines = @(Read-Lines $log)
Check ($lines.Count -eq 1 -and $lines[0] -eq 'start | D:\v\Show S01E1.mkv | D:\v\Show S01E2.mkv | D:\v\Show S01E10.mkv') "no --explorer-* option, three files picked: one start, natural order, first on the left ($($lines -join ' / '))"
Remove-Item $log -ErrorAction SilentlyContinue
$pickLeftFile = Join-Path $work 'pick.txt'
Remove-Item $pickLeftFile -ErrorAction SilentlyContinue
Set-Content -LiteralPath $pickFile -Value @('D:\v\only.mkv') -Encoding UTF8
Wait-All @(Start-Shell @())
Check (-not (Test-Path $log) -and -not (Test-Path $messages)) 'no --explorer-* option, one file picked, second dialog cancelled: nothing starts, nothing is shown'
Set-Content -LiteralPath $pickLeftFile -Value 'D:\v\left.mkv' -Encoding UTF8
Wait-All @(Start-Shell @())
$lines = @(Read-Lines $log)
Check ($lines.Count -eq 1 -and $lines[0] -eq 'start | D:\v\left.mkv | D:\v\only.mkv') "no --explorer-* option, one file picked: the left video is asked for, then one start ($($lines -join ' / '))"
Remove-Item $messages, $log, $pickFile, $pickLeftFile -ErrorAction SilentlyContinue
Set-Content -LiteralPath $pickFile -Value @("D:\v\caf$([char]0xE9).mkv", 'D:\v\b.mkv') -Encoding UTF8
Wait-All @(Start-Shell @('--no-settings-file'))
$lines = @(Read-Lines $log)
Check ($lines.Count -eq 1 -and $lines[0] -eq 'start | --no-settings-file | D:\v\b.mkv | D:\v\caf' + [char]0xE9 + '.mkv') "an argument given to the launcher is passed on before the videos ($($lines -join ' / '))"

Remove-Item Env:VIDEO_COMPARE_SHELL_TEST_DIR, Env:VIDEO_COMPARE_STUB_LOG
Remove-Item -LiteralPath $Scratch -Recurse -Force
if ($failures -gt 0) { Write-Host "$failures check(s) failed"; exit 1 }
Write-Host 'Test-ShellLauncher: all checks passed'
