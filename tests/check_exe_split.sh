#!/bin/sh
# Checks the split of the Explorer menu code between the two Windows executables:
#   video-compare.exe       keeps the registry code (explorer_menu.cpp) and has nothing of the gathering, the named mutex, the spool
#                           folder or the left reference (explorer_gather.cpp);
#   video-compare-shell.exe has the gathering and the left reference and nothing of the registry code.
# (A named mutex, spool files and registry writes in one executable looked like malware to Windows Defender.)
# The makefile itself stops with an error when explorer_gather.o or shell_launcher.o would be part of video-compare.exe's objects.
# Usage: tests/check_exe_split.sh [video-compare.exe] [video-compare-shell.exe]; run after make. Works on stripped files too.
main=${1:-video-compare.exe}
launcher=${2:-video-compare-shell.exe}
failures=0

must_not_contain() {
  if grep -a -q -- "$2" "$1"; then
    echo "FAIL: $1 contains '$2'"
    failures=$((failures + 1))
  fi
}
must_contain() {
  if ! grep -a -q -- "$2" "$1"; then
    echo "FAIL: $1 does not contain '$2'"
    failures=$((failures + 1))
  fi
}

for file in "$main" "$launcher"; do
  if [ ! -f "$file" ]; then
    echo "FAIL: $file not found"
    exit 1
  fi
done

# video-compare.exe: registry code yes, gathering no.
must_contain "$main" "RegDeleteTreeW"
must_contain "$main" "RegCreateKeyExW"
must_not_contain "$main" "VideoCompareMod.ExplorerGather"
must_not_contain "$main" "video-compare-explorer"
must_not_contain "$main" "left-reference.txt"
must_not_contain "$main" "Select two or more videos"
must_not_contain "$main" "Choose a left reference first"

# video-compare-shell.exe: gathering yes, registry no.
must_contain "$launcher" "VideoCompareMod.ExplorerGather"
must_contain "$launcher" "left-reference.txt"
must_contain "$launcher" "Select two or more videos"
must_not_contain "$launcher" "RegCreateKeyExW"
must_not_contain "$launcher" "RegSetValueExW"
must_not_contain "$launcher" "RegDeleteTreeW"
must_not_contain "$launcher" "VideoCompareMod.Menu"

if [ "$failures" -gt 0 ]; then
  echo "$failures check(s) failed"
  exit 1
fi
echo "check_exe_split: all checks passed"
