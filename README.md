<p align="center">
  <img src="assets/icons/icon-1-split.svg" alt="video-compare Mod by Rafmib icon" width="128" height="128">
</p>

<h1 align="center">video-compare Mod by Rafmib</h1>

<p align="center">
  <b>Play two videos in sync and see exactly what an encode, a resize or a filter changed.</b>
</p>

<p align="center">
  <a href="https://github.com/rafmib/video-compare-Mod-by-Rafmib/releases">Download</a>
  &nbsp;|&nbsp;
  <a href="https://github.com/rafmib/video-compare-Mod-by-Rafmib/issues">Issues</a>
  &nbsp;|&nbsp;
  <a href="https://github.com/pixop/video-compare">Upstream</a>
</p>

<p align="center">
  <img alt="Platform: Windows" src="https://img.shields.io/badge/platform-Windows-0078D6?style=flat-square">
  <img alt="Language: C++14" src="https://img.shields.io/badge/language-C%2B%2B14-00599C?style=flat-square">
  <img alt="Licence: GPL v2" src="https://img.shields.io/badge/licence-GPL%20v2-blue?style=flat-square">
</p>

<p align="center">
  <img src="docs/media/hero.jpg" alt="Split view of a source video (left) and a low-bitrate encode (right), with the transport bar at the bottom" width="900">
</p>

`video-compare` shows two videos in one window, played in sync, with a movable split line, a magnifier, a subtraction
view and stacked layouts. It is built for judging codecs, encoder settings, resizing algorithms, denoisers and other
processing: you can see where the picture got worse, and by how much. The two inputs may differ in resolution,
frame rate, scanning method, color format, dynamic range, container, codec or duration, and FFmpeg's flexibility also lets
it compare images and image sequences.

This is an independent fork of [pixop/video-compare](https://github.com/pixop/video-compare) by Jon Frydensbjerg. It is
**not affiliated with or endorsed by pixop**; all credit for the original program goes to its authors (see
[Credits and licence](#credits-and-licence)). The fork keeps following upstream and adds a Windows installer, a settings
screen, a transport bar, Explorer integration and more, listed below.

> The screenshots show a short extract of *Tears of Steel* (see [Footage credit](#footage-credit)) next to a copy of it
> re-encoded with x264 at CRF 36, a deliberately poor encode so that the differences are easy to see.

**Jump to:** [Features](#features) | [Install](#install-windows) | [Usage](#usage) | [Controls](#controls) | [Build](#build) | [Credits and licence](#credits-and-licence)

## Features

### Split, zoom and difference views

Move the mouse across the window to slide the split line between the two videos. Scroll to zoom on the pixel under the
cursor, press `4` to `9` for fixed zoom levels, and hold `Z` (or `C`) to get a magnifier that shows the area around the cursor,
split between the two videos, in a lower corner.

<p align="center">
  <img src="docs/media/zoom-loupe.jpg" alt="The magnifier in the lower-left corner showing the same detail of the source and of the encode, the encode being blocky" width="800">
</p>

Press `0` for the subtraction view, which shows the difference between the two videos, and `Y` or `U` to cycle through
its variants (luminance only, for example). Identical content shows no difference.

<p align="center">
  <img src="docs/media/subtraction.jpg" alt="Subtraction view: the left half shows the source, the right half the difference between source and encode" width="800">
</p>

Prefer both pictures in full? `Shift+M` cycles the layout between the split view, a vertical stack and a horizontal stack
(`-m vstack` or `-m hstack` on the command line).

<p align="center">
  <img src="docs/media/side-by-side.jpg" alt="Horizontal stack: the source on the left and the encode on the right" width="900">
</p>

Comparing a reference against several renditions works too: give more than two files and switch the right video with `Tab`.
HDR10, HLG, HDR10+ and Dolby Vision sources are shown through one shared tone mapping for both sides, so the comparison is
fair (see [Usage](#usage)).

### Settings dialog and quick settings

Press `Ctrl+,` (or click the gear button at the right end of the transport bar, then **All settings...**) to open the
settings dialog. Display, tone and color, playback and seeking, performance and Windows integration settings are in
tabs. Most apply at once (marked **Live**); start-up settings such as the window at start, 10-bit output, the frame buffer
or hardware decoding apply at the next launch (marked **Restart**). Everything is saved to a settings file that is read at
start; `--no-settings-file` ignores it.

<p align="center">
  <img src="docs/media/settings-display.jpg" alt="The Display tab of the settings dialog: display mode, window at start, UI scale, interface font, application icon and texture filtering" width="800">
</p>

A click on the gear button opens a **quick settings** popover with the settings you change most often during a comparison:
tone mapping, exposure, dither, texture filtering, layout, seek accuracy and the loop mode, each with its keyboard
shortcut. It does not dim or pause the video; a click elsewhere or `Escape` closes it.

<p align="center">
  <img src="docs/media/quick-settings.jpg" alt="The quick settings popover above the gear button, over the playing comparison" width="800">
</p>

### Windows Explorer integration

Register a **Video-compare** submenu in the right-click menu of video files, from the **Windows integration** tab (or with
the Register button of the quick settings popover). It is registered for the current user only and needs no administrator
rights. Its entries:

- **Compare selected videos**: select two or more videos, right-click one and choose this entry. One window opens with the
  first file (in natural name order, so `Film 2` comes before `Film 10`) on the left and the others as right videos.
- **Set as left reference** and **Compare with left reference**: mark a video in one folder as the left side, then
  right-click a video in another folder to compare it with that reference.
- **Compare with...**: right-click a video, then choose the left video in a file dialog.

The switches sit next to their labels, with a small preview of the menu on the right. You also choose whether the entries sit
in the submenu or directly in the menu, and which file types get them. **Unregister** removes everything again.

<p align="center">
  <img src="docs/media/settings-windows-integration.jpg" alt="The Windows integration tab: registration status, one switch per menu entry, a preview of the right-click menu, placement and file types" width="800">
</p>

<details>
<summary>How the menu works</summary>

The default file types are `.mkv`, `.mp4`, `.m2ts`, `.ts`, `.mov`, `.webm` and `.hevc`; `.avi`, `.h264` and `.y4m` can be
added. The tab follows the application icon you choose. The menu entries start `video-compare-shell.exe`, a small
program shipped next to `video-compare.exe`. It has no console window and does the work of the menu itself: it gathers the
files of a multi-selection, remembers the left reference (`left-reference.txt`, next to the settings file), shows the
file dialog of **Compare with...** and any message, then starts `video-compare.exe` once with the videos. Keep the two
files in the same folder: **Register** is refused with a message when `video-compare-shell.exe` is missing.
**Re-register** after moving the program or changing the options.

</details>

Started without any file, `video-compare-shell.exe` (what the Start menu and desktop shortcuts of the setup program run)
opens a file dialog instead; see [Starting without files](#starting-without-files).

### Automatic updates

Installed and portable copies check GitHub once a day for a newer release and tell you with an **Update available** chip
in the transport bar. Nothing is downloaded until you click **Install** in the **About** tab, which also shows the new
version and its release notes. The check can be turned off there. See [Updating](#updating) for what exactly happens.

<p align="center">
  <img src="docs/media/settings-about-updates.jpg" alt="The About tab with the UPDATES section: an update is available, with Check now and Install buttons and the automatic check switch" width="800">
</p>

> The update shown here is an illustration: the version number and the release notes line are placeholders.

### More features

- a shared HDR (PQ/HLG) to SDR display transform (`--tone-map-mode mobius|bt2390|off`, `--tone-peak-nits`,
  `--tone-exposure`, `--tone-look`) computed once per frame in the converter; it replaces upstream's FFmpeg `tonemap`
  algorithms (`-M/--tone-map-algorithm` and the per-side peak and boost options are reported as removed);
- static blue-noise dithering of 10-bit and HDR sources to 8-bit output (`--no-dither`, `G`);
- a bottom transport bar with a seek timeline, frame stepping, loop modes and status chips, source-aware and
  asynchronous seeking, automatic video sync and 1:1 pixel zoom (`4`);
- high DPI mode and an automatic UI scale by default on Windows, the window opening on the display under the mouse cursor,
  and a remembered window size;
- selectable application icons (`--app-icon`) and a choice of interface font (`--font`);
- automatic crop detection for mismatched or letterboxed inputs (`--auto-crop`);
- source frame hints for samples cut from the middle of a film: a separated token such as `F157845` in a file name
  (`movie.mkv` against `movie-sample F157845.mkv`) makes that file's first frame source frame 157845, and the comparison
  starts at the first frame both files share;
- `--frame-buffer-on-demand` and other measured performance work (threaded conversion, upload and text caches,
  `scripts/Run-PerformanceScenario.ps1`);
- everything upstream offers, such as scopes (histogram, vectorscope, waveform), interactive crop, time shift, per-side
  filters, decoders and hardware acceleration, and image similarity metrics (`M`).

The program prints `[Mod by Rafmib]` after the upstream version in `--version`.

## Install (Windows)

Windows 10 or later, 64-bit. Releases are on the [releases page](https://github.com/rafmib/video-compare-Mod-by-Rafmib/releases).

**With the setup program (recommended):**

1. Download `video-compare-<version>-win64-setup.exe` from the latest release.
2. Run it. It installs for the current user only, without administrator rights, into
   `%LOCALAPPDATA%\Programs\video-compare`, with a Start menu shortcut, an optional desktop shortcut and an entry in
   Windows' list of installed apps.
3. Start **video-compare** from the Start menu and pick your videos (see [Starting without files](#starting-without-files)),
   or register the Explorer menu from the settings.

The uninstaller removes the Explorer menu entries and asks whether to delete the settings.

**As a portable copy:**

1. Download `video-compare-<version>-win64-portable.zip`.
2. Extract it anywhere you can write to (a folder of your own, a USB stick).
3. Run `video-compare-shell.exe` to pick videos, or `video-compare.exe` from a command prompt. The `portable.txt` file in the
   archive marks the copy as portable; nothing is written outside the folder except the settings file in
   `%APPDATA%\video-compare` (use `--no-settings-file` to avoid that).

Both packages already contain FFmpeg, SDL2 and SDL2_ttf, so there is nothing else to install. The release also carries
`video-compare-<version>-win64-app.zip`, `video-compare-ffmpeg-<version>-win64.zip` and `update.json`: these are what the
built-in updater downloads (the FFmpeg package only when the FFmpeg version changes), you do not need them by hand.

The packages are not code-signed, so Windows SmartScreen may warn about the setup program the first time.
`licenses\FFMPEG-SOURCE.txt` in every package says where the source of the bundled FFmpeg build comes from.
A copy that was only extracted from another zip, or built from source, has neither marker file and never updates itself.

### Starting without files

Start `video-compare-shell.exe` (this is what the Start menu and desktop shortcuts of the setup program run) without any
file and it opens a file dialog where you select two or more videos with Ctrl or Shift: the first selected file (in
natural name order) is the left video and the others are right videos, and `video-compare.exe` starts with them.
Selecting only one file opens a second dialog for the left video. Cancelling a dialog does nothing.
Double-clicking `video-compare.exe` itself, or dropping one video on it, opens the same dialogs instead of flashing a
console window. Started from a command prompt, `video-compare.exe` works as before.

### Updating

The setup program and the portable archive put a marker file (`installed.txt` or `portable.txt`) next to the program. Only a
copy with a marker, in a folder the current user can write to, takes part in updates. The built-in updater is opt-out and
never installs anything by itself:

- once a day (and on **Check now**) the program asks GitHub's release API for the latest release of this repository over
  HTTPS, in a background thread. Nothing else is downloaded or sent, and the program works the same when the
  check fails or there is no network. Turn the daily check off with **Check for updates automatically** in
  Settings, About tab (`check-updates = off` in the settings file); **Check now** still works. With
  `--no-settings-file` there is no daily check, because the time of the last check cannot be saved.
- when a newer version exists, an **Update available** chip appears in the transport bar and the About tab shows the
  new version, the release notes and an **Install** button.
- **Install** starts `video-compare-update.exe`, a small separate program next to `video-compare.exe`, and closes the
  window. The helper downloads the application package (and the FFmpeg package only when the FFmpeg version changed),
  checks the SHA-256 of every download against the value in the release's `update.json`, unpacks into an
  `update-staging` folder next to the program, then swaps the files: each old file is renamed to `<name>.old`, the new one
  moved in, and everything is put back if any step fails. It then starts `video-compare.exe` again with the same
  arguments. The `.old` files are deleted at the next start. If a check or a download fails, the installed copy is left
  untouched.

The updater does not run any other program, writes nothing to the registry and uses no administrator rights. The
update packages are unpacked with [miniz](https://github.com/richgel999/miniz) (MIT licence).

On Linux and macOS, or to install through a package manager (Arch Linux AUR, Homebrew), see the
[upstream project](https://github.com/pixop/video-compare): those packages provide upstream `video-compare`, not this
fork. To use the fork there, [build it yourself](#build).

## Usage

On Windows you rarely need the command line: start from the Explorer menu or the Start menu, and change the options in
the settings dialog (gear button or `Ctrl+,`), which saves them for the next launch. The command line is still there for
scripts and one-off runs:

    video-compare [OPTIONS]... LEFT RIGHT [RIGHT2 RIGHT3 ...]

| Example | What it does |
|---|---|
| `video-compare source.mkv encode.mkv` | Compare two videos in split view |
| `video-compare source.mkv encode1.mkv encode2.mkv` | One reference on the left, several renditions on the right (switch with `Tab`) |
| `video-compare -m vstack source.mkv encode.mkv` | Stack the videos (`hstack` for side by side) instead of the split view |
| `video-compare -t 0.080 source.mkv encode.mkv` | Shift the right video by 80 ms when the two are not aligned |
| `video-compare -l crop=iw:ih-240 -r format=gray source.mkv encode.mkv` | Apply FFmpeg filters to the left (`-l`), right (`-r`) or both (`-i`) inputs |
| `video-compare path/to/video.mkv __` | Compare a video with itself, e.g. with different filters on each side |
| `video-compare --tone-map-mode bt2390 hdr_source.mkv hdr_encode.mkv` | Choose the HDR to SDR transform (`mobius`, `bt2390` or `off`) |
| `video-compare -w 1280x720 source.mkv encode.mkv` | Open the window at a given size (`-W` fits the display) |
| `video-compare --hwaccel cuda source.mkv encode.mkv` | Decode with hardware acceleration |

Run `video-compare --help` for every option. Most of them work as in upstream, whose
[README](https://github.com/pixop/video-compare#usage) has more examples (demuxers, decoders, per-video options with `::`).

<details>
<summary><b>HDR tone mapping</b></summary>

HDR inputs (HDR10, HLG, HDR10+, Dolby Vision) are converted to SDR for display by one shared, static transform, the
same for every input, so that two encodes of the same source can be compared fairly. HDR side data (MaxCLL, mastering
display, RPU) is ignored, so a missing tag cannot change the picture.

- `mobius` (default): the Mobius tone curve, source peak 10000 nits.
- `bt2390`: BT.2408 reference white (203 nits) and a BT.2390 roll-off up to `--tone-peak-nits`.
- `off` (shown as `Raw HDR`): no tone mapping; the PQ/HLG code values are shown as if they were SDR.

`--tone-exposure` shifts the exposure of all inputs by -3 to +3 EV. In the status bar, the `Tone` chip cycles the modes
and the `Expo` chip steps the exposure (`Ctrl+T` and `Ctrl+B` from the keyboard).

</details>

## Configuration file

To keep your preferred settings across launches, create a `video-compare.opt` file in the directory
from which you run `video-compare`. The file is loaded automatically and can contain the same
options you would normally pass on the command line. For example, to reverse the mouse wheel
zoom direction, add:

```text
--wheel-sensitivity -1
```

You can specify multiple options in the file. For a configuration stored elsewhere, use
`--options-file path/to/settings.opt`.

## Controls

Press `H` in the program for the on-screen help, or run `video-compare --show-controls`. `Ctrl+,` opens the settings dialog
(see [Settings dialog and quick settings](#settings-dialog-and-quick-settings)). The long key lists are folded below.

<details>
<summary><b>Basic keyboard shortcuts</b></summary>

- `H`: Toggle on-screen help text for controls
- `V`: Toggle video info overlay
- `Space`: Toggle play/pause
- `,`: Toggle bidirectional in-buffer loop/pause
- `.`: Toggle forward-only in-buffer loop/pause
- `Escape`: Quit
- `Left arrow`: Seek 1 second backward
- `Right arrow`: Seek 1 second forward
- `Up arrow`: Seek 15 seconds forward
- `Down arrow`: Seek 15 seconds backward
- `Page up`: Seek 600 seconds forward
- `Page down`: Seek 600 seconds backward
- `Z`: Magnify area around cursor (shown in lower-left corner)
- `C`: Magnify area around cursor (shown in lower-right corner)
- `J`: Reduce playback speed
- `L`: Increase playback speed
- `A`: Move to the previous frame in the buffer
- `D`: Move to the next frame in the buffer
- `E`: Re-center view around mouse position
- `R`: Global re-center and reset zoom to 100% (x1)
- `S`: Swap left and right video
- `Tab`: Cycle through right videos
- `1`: Toggle hide/show left video
- `2`: Toggle hide/show right video
- `3`: Toggle hide/show HUD and bottom transport bar
- `4`: Zoom to 1:1 pixels
- `5`: Zoom 50% (x0.5)
- `6`: Zoom 100% (x1)
- `7`: Zoom 200% (x2)
- `8`: Zoom 400% (x4)
- `9`: Zoom 800% (x8)
- `0`: Toggle video/subtraction mode
- `+`: Time-shift right video 1 frame forward
- `-`: Time-shift right video 1 frame backward

</details>

<details>
<summary><b>Advanced keyboard shortcuts</b></summary>

- `P`: Print mouse position and pixel value under cursor to console
- `M`: Print image similarity metrics to console
- `F`: Save both frames and the on-screen content as PNG images
- `I`: Toggle fast/high-quality resizing for input alignment
- `T`: Toggle nearest-neighbor/bilinear video texture filtering
- `G`: Toggle static blue-noise dither for the 8-bit display path
- `Y`: Cycle through subtraction modes
- `U`: Toggle luminance-only subtraction mode
- `W`: Fit and center window to current video view
- `X`: Show the current video frame and UI update rates (FPS)
- `F1`: Toggle Histogram window
- `F2`: Toggle Vectorscope window
- `F3`: Toggle Waveform window
- `F4` / `Shift+F4`: Cycle seek accuracy forward/backward
- `Ctrl+F4`: Toggle responsive/legacy seek mode
- `Alt+Enter`: Toggle fullscreen
- `Shift+L`: Crop left video interactively
- `Ctrl+L`: Clear crop on left video
- `Ctrl+Shift+L`: Copy left crop to all right videos
- `Shift+R`: Crop right video interactively
- `Ctrl+R`: Clear crop on right video
- `Ctrl+Shift+R`: Copy right crop to left
- `Shift+B`: Crop both videos to the same area
- `Backspace`: Undo last crop operation
- `Shift+D`: Decode and advance one frame
- `Shift+A`: Seek to the previous frame (best with intra-frame formats)
- `Ctrl+Shift+D`: Seek to the next keyframe
- `Ctrl+Shift+A`: Seek to the previous keyframe
- `Shift+M`: Cycle display mode
- `Shift+S`: Cycle aspect view mode
- `Shift+F`: Select a region and save cutouts as PNGs
- `Shift+4..9`: Physical pixel scale 25–800%
- `Shift+X`: Print display state to console
- `Shift+W`: Restore saved window size
- `Ctrl+W`: Restore startup window size
- `Ctrl+Shift+W`: Save current window size
- `Ctrl+Shift+1..0`: Switch directly to right video 1–10
- `Ctrl+T` / `Ctrl+Shift+T`: Cycle the tone mode (Raw HDR / SDR Mobius / SDR BT.2390) forward/backward for all inputs
- `Ctrl+B` / `Ctrl+Shift+B`: Exposure +/- 0.5 EV for all inputs (hidden in Raw HDR)
- `Ctrl+C` / `Cmd+C`: Copy the current timestamp of the left video to the clipboard
- `Ctrl+V` / `Cmd+V`: Paste a timestamp from the clipboard and seek to that position
- `Ctrl` + `+/-`: Time-shift right video by 10 frames
- `Alt` + `+/-`: Time-shift right video by 100 frames

</details>

### Mouse Controls

Move the mouse horizontally to adjust the movable slider position.

Scroll the mouse wheel up to zoom in and down to zoom out, on the pixel under the cursor. Pan the view by moving the mouse while holding down the right button.

Use the bottom timeline to seek. Click or drag the timeline for absolute time navigation. You can also left-click the video area to seek by horizontal position, matching the original quick-seek behavior.

Use the bottom transport buttons for play/pause, frame stepping, short seeks, loop mode, and active right-video switching. The Loop button cycles `OFF`, `FW` (loop forward), `BW` (loop backward, as the Play backward button) and `PP` (ping-pong).

The bottom status row shows compact comparison state, including left/right video info, active right index, current time, display mode, seek mode, seek accuracy, tone mode, exposure (not in Raw HDR), playback speed, right offset, loop mode, and buffer position. Click the `Tone` chip to cycle `Raw HDR`, `SDR Mobius` and `SDR BT.2390`, and the `Expo` chip to step the exposure.

When HDR content-light metadata is present, the HUD also shows compact lower-corner labels for each visible
side, such as `MaxCLL 1082 nits | MaxFALL 664 nits`. These labels are useful for spotting different HDR tags
while comparing HDR10, HDR10+, or Dolby Vision profile 8 sources. Press `3` to hide the HUD if you need a clean
image.

### Other

Hold `Ctrl` or `Shift` for smaller relative seek, playback-speed, and zoom adjustments where available.
Availability may depend on conflicts with application shortcuts or operating system bindings.

## Build

The Windows build is what the releases are made from. For Linux and macOS, follow the build instructions of the
[upstream project](https://github.com/pixop/video-compare); the fork's sources build there too, with the system FFmpeg, SDL2
and SDL2_ttf development packages, but only Windows is tested and released.

### Windows

Requirements: a MinGW-w64 toolchain with GNU Make (for example [w64devkit](https://github.com/skeeto/w64devkit), or the
`mingw-w64-x86_64-gcc`, `mingw-w64-x86_64-make` and `mingw-w64-x86_64-binutils` packages of MSYS2 MINGW64), plus `wget`,
`unzip`, `tar` and `7z` for the dependency script. The script downloads the pinned FFmpeg, SDL2 and SDL2_ttf development
packages, checks their SHA-256 and unpacks them next to the sources (the versions are in `windows_deps.mk`):

```sh
./download_and_extract_windows_deps.sh ffmpeg
./download_and_extract_windows_deps.sh sdl2
./download_and_extract_windows_deps.sh sdl2_ttf
make -j8
```

(`mingw32-make -j8` with MSYS2.) The build produces three programs in the repository root: `video-compare.exe` (the
comparison program), `video-compare-shell.exe` (the launcher used by the Explorer menu and the Start menu shortcuts) and
`video-compare-update.exe` (the updater helper). Run them with the DLL folders of FFmpeg, SDL2 and SDL2_ttf on `PATH`, or
copy the DLLs next to the programs. `scripts\Publish-Release.ps1` builds the release packages (setup program, portable
archive and updater packages) from a finished build. `make check` runs the unit tests.

## Notes

1. Audio playback is not supported.
2. Keep time-shifts below a few seconds for the best experience.
3. Seeks use responsive keyframe mode by default: nearby paused jumps can reuse the frame buffer, longer jumps snap to the fastest rough preview frame with a `Syncing...` overlay. Use `--seek-accuracy hybrid` to preview and then refine toward the exact requested frame, `--seek-accuracy exact` for frame-accurate blocking seeks, or `--seek-mode legacy` to restore the original full-pipeline blocking seek behavior.
4. Runtime mode changes show a temporary on-screen message with the new setting. Tone mode and exposure shortcuts apply to all inputs and refresh the current position so paused comparisons update immediately.
5. The frame buffer holds `--frame-buffer-size` (default 50) RGB frame pairs, which costs about 37 MB per pair for two 3840x1608 videos in 8-bit mode (twice that with `--10-bpc`). Use `--frame-buffer-on-demand` to keep only the displayed frame in RAM: pressing `A`, play-backward, or starting an in-buffer loop then shows `Building frame history...` for a few seconds while the history is re-decoded with an exact seek, and resuming playback or seeking releases it again. This option cannot be combined with `--auto-loop-mode`.
   In this mode the decoded, filtered, and converted pipeline queues also default to one frame per side, and the converted-frame reuse pool is disabled, so the RAM-saving behavior applies to the whole pipeline. Set `VIDEO_COMPARE_DECODED_FRAME_QUEUE_SIZE`, `VIDEO_COMPARE_FILTERED_FRAME_QUEUE_SIZE`, `VIDEO_COMPARE_CONVERTED_FRAME_QUEUE_SIZE`, or `VIDEO_COMPARE_CONVERTED_FRAME_POOL_SIZE` when a deliberate throughput/memory trade-off is needed.

### Seek modes

- `responsive`: Default seek engine. It keeps the UI responsive by reusing buffered frames when possible and by
  decoding only the active right video in multi-right comparisons.
- `legacy`: Original full-pipeline behavior. It is more blocking, but useful as a compatibility fallback if a
  specific source behaves oddly with responsive seeking.
- `keyframe`: Default and fastest browsing mode. It primes container keyframe indexes when available, then snaps
  to a rough synchronized keyframe preview near the requested movie time without refining to the exact frame.
- `hybrid`: It shows a fast preview after longer seeks, then refines toward the exact target frame.
- `exact`: Most precise seeking. It waits for the pipeline to land on the requested frame, which can feel slower.

## Contributing

We're always looking for ways to improve and expand the tool. Your feedback and contributions are appreciated: open an
[issue](https://github.com/rafmib/video-compare-Mod-by-Rafmib/issues) for bugs and ideas. Changes to the parts that come
from upstream may be better proposed to the [upstream project](https://github.com/pixop/video-compare) too.

## Credits and licence

This is a modified version of [video-compare](https://github.com/pixop/video-compare), which was created by
Jon Frydensbjerg (pixop) and is maintained with the help of its community. The upstream code is mainly based on the
excellent video player GitHub project: https://github.com/pockethook/player

The modifications (2026) are by Rafmib: the settings dialog and settings file, the bottom transport bar and
source-aware seeking, the shared HDR to SDR tone mapping options, automatic crop detection, the on-demand frame buffer
and other performance work, blue-noise dithering, selectable application icons, the interface font choice, the Explorer
integration, the installer and the updater.

Third-party parts (see [licenses/THIRD-PARTY-NOTICES.txt](licenses/THIRD-PARTY-NOTICES.txt) for the licence texts):

- [FFmpeg](https://github.com/FFmpeg/FFmpeg) (decoding, filters, scaling; the Windows packages bundle the Gyan.dev
  GPL full shared build), [SDL2](https://github.com/libsdl-org/SDL) and [SDL2_ttf](https://github.com/libsdl-org/SDL_ttf)
  (zlib licence);
- [stb](https://github.com/nothings/stb) (`stb_image_write.h`, MIT licence);
- [miniz](https://github.com/richgel999/miniz) (MIT licence, `third_party/miniz.c`): unpacks the update packages in
  `video-compare-update.exe`;
- the embedded fonts Source Code Pro and Inter (SIL Open Font License 1.1,
  [licenses/LICENSE-Inter-OFL-1.1.txt](licenses/LICENSE-Inter-OFL-1.1.txt));
- the Mobius tone curve, after the `tonemap` filter of FFmpeg (`vf_tonemap`), and the BT.2390 EETF, after
  ITU-R BT.2390.

### Footage credit

The screenshots in this README were made from the open movie
[*Tears of Steel*](https://mango.blender.org/) (c) Blender Foundation | mango.blender.org, released under the
[Creative Commons Attribution 3.0](https://creativecommons.org/licenses/by/3.0/) licence. A cropped extract of the
1080p version was compared with a copy of itself re-encoded with x264 at CRF 36.

### License

`video-compare` and this modified version are licensed under the [GNU General Public License version 2](LICENSE.md),
like the original.
Third-party software and the corresponding license texts are listed in
[licenses/THIRD-PARTY-NOTICES.txt](licenses/THIRD-PARTY-NOTICES.txt).

Binary redistributions of `video-compare`, including installers, application bundles, and GUI
frontends that package the executable, must include `LICENSE.md` and the applicable third-party
notices and license texts. The simplest approach is to preserve the complete `licenses/` directory
unchanged.

Source code for each official release is available from the corresponding GitHub release and
repository tag. Redistributors of binary builds must also provide access to the complete
corresponding source code as required by GPLv2.
