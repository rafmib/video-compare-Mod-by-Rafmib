# <img src="assets/icons/icon-1-split.svg" alt="Logo" width="32"/>&nbsp; video-compare Mod by Rafmib

A modified version of [pixop/video-compare](https://github.com/pixop/video-compare) by Jon Frydensbjerg.
See [What this mod adds over upstream](#what-this-mod-adds-over-upstream) and [Credits and licence](#credits-and-licence).

Split-screen video comparison tool written in C++14, utilizing FFmpeg libraries and SDL2. It provides
interactive navigation and playback controls, along with various analysis tools and customizable display options.

`video-compare` can be used to visually compare the impact of codecs, resizing algorithms, and other modifications
on two video files played in sync. The tool is versatile, allowing videos of differing resolutions, frame rates,
scanning methods, color formats, dynamic ranges, input protocols, container formats, codecs, or durations.

Thanks to FFmpeg's flexibility, `video-compare` is also capable of comparing images or image sequences.

### What this mod adds over upstream

This is a fork of [pixop/video-compare](https://github.com/pixop/video-compare) (upstream version shown first by
`--version`, followed by `[Mod by Rafmib]`). It tracks upstream and adds:

- a shared HDR (PQ/HLG) to SDR display transform (`--tone-map-mode mobius|bt2390|off`, `--tone-peak-nits`,
  `--tone-exposure`, `--tone-look`) computed once per frame in the converter;
  it replaces upstream's FFmpeg `tonemap` algorithms (`-M/--tone-map-algorithm` and per-side peak/boost options are
  reported as removed);
- static blue-noise dithering of 10-bit and HDR sources to 8-bit output (`--no-dither`, `G`);
- a bottom transport bar, source-aware and asynchronous seeking, automatic video sync and 1:1 pixel zoom (`4`);
- a quick settings popover (a click on the gear button at the right end of the transport bar) with the settings changed
  most often during a comparison: tone mapping, exposure, dither, texture filtering, layout, seek accuracy and the loop playing now
  (Off, Forward, Backward, Ping-pong: the same state as the transport bar's Loop button, not saved),
  each with its keyboard shortcut where one exists, the Explorer menu status with a Register or Unregister button, and an
  "All settings..." link; it does not dim or pause the video, and a click elsewhere or Escape closes it;
- a settings dialog (Ctrl+comma, or "All settings..." in the popover) with display, tone, playback and interface font
  settings that apply at once ("Live"), start-up settings that apply at the next launch ("Restart": window at start
  (default size, fit to display, or the last window size; and fullscreen),
  10 bits per component, automatic crop, frame buffer size and on-demand history, hardware decoding, scope windows),
  and an About tab with the version, a copy button, the settings folder, an export of the saved settings as an options
  file and a "Reset all". Everything is saved to a settings file that is read at start (`--no-settings-file` ignores it);
- a built-in updater for the installed and portable Windows copies (see [Updating](#updating)), and a file picker when
  the program is started without files (see [Starting without files](#starting-without-files-windows));
- selectable application icons (`--app-icon`) and a choice of interface font (`--font`);
- automatic crop detection for mismatched or letterboxed inputs (`--auto-crop`);
- `--frame-buffer-on-demand` and other measured performance work (threaded conversion, upload and text caches,
  `scripts/Run-PerformanceScenario.ps1`).

## Installation

The package-manager installs below provide the upstream `video-compare`, not this mod. For this mod, use the
Windows releases or [build it yourself](#build).

### Arch Linux

Install [via AUR](https://aur.archlinux.org/packages/video-compare):

```sh
git clone https://aur.archlinux.org/video-compare.git
cd video-compare
makepkg -sic
```

### Homebrew

Install [via Homebrew](https://formulae.brew.sh/formula/video-compare):

```sh
brew install video-compare
```

For more advanced use cases, it is also recommended to install [ffmpeg-full](https://formulae.brew.sh/formula/ffmpeg-full)
instead of the default FFmpeg:

```sh
brew install ffmpeg-full
```

The standard formula is somewhat minimal, while `ffmpeg-full` adds broader codec and format support (e.g., JPEG XL).

### Pre-compiled Windows 10 binaries

Pre-built Windows 10 x86 64-bit releases of this mod are available from the [releases page](../../releases). Each release has
three ways to get the program:

- **Setup program** (`video-compare-<version>-win64-setup.exe`): installs for the current user only, without administrator
  rights, into `%LOCALAPPDATA%\Programs\video-compare`, with a Start menu shortcut and an optional desktop shortcut, and
  an entry in Windows' list of installed apps. The uninstaller also removes the Explorer menu entries and asks whether to
  delete the settings.
- **Portable archive** (`video-compare-<version>-win64-portable.zip`): extract it anywhere you can write to (a folder
  of your own, a USB stick). The `portable.txt` file in the archive marks the copy as portable; nothing is written
  outside the folder except the settings file in `%APPDATA%\video-compare` (use `--no-settings-file` to avoid that).
- **Packages for the updater** (`...-win64-app.zip` and `...-ffmpeg-<version>-win64.zip`, plus `update.json`): these are
  what the built-in updater downloads; you do not need them by hand. The app package has the program and its licences
  without the FFmpeg, SDL2 and SDL2_ttf libraries; the FFmpeg package has those libraries.

A copy that was only extracted from a zip other than the portable archive, or built from source, has neither marker file
and never updates itself.

The setup program, the portable archive and the packages are not code-signed, so Windows SmartScreen may warn about the
setup program the first time. `licenses\FFMPEG-SOURCE.txt` in every package says where the source of the bundled FFmpeg
build comes from.

#### Starting without files (Windows)

Start `video-compare-shell.exe` (this is what the Start menu and desktop shortcuts of the setup program run) without any
file and it opens a file dialog where you select two or more videos with Ctrl or Shift: the first selected file (in
natural name order) is the left video and the others are right videos, and `video-compare.exe` starts with them. Cancelling the dialog does
nothing. Selecting only one file shows a short message, because a comparison needs at least two. Starting
`video-compare.exe` yourself from a command prompt works as before.

#### Updating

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

### Compile from source

[Build it yourself](#build).

## GUI Launchers

### Windows

[Video-Compare GUI](https://github.com/TetzkatLipHoka/VideoCompareGUI) provides a graphical frontend with `video-compare` bundled, so no separate installation is required. Other community options include integration with **Beyond Compare** or **Total Commander**; see the [discussion](https://github.com/pixop/video-compare/issues/81).

### macOS

[Video-Compare GUI (macOS)](https://github.com/suomi35/VideoCompareGUI) is a native macOS frontend with drag-and-drop file selection, graphical configuration, and live command previews. It requires `video-compare` to be pre-installed.

## Screenshots

Visual compare mode:
![Visual compare mode](docs/images/screenshot_1.jpg?raw=true)

Subtraction mode (plus time-shift, 200% zoom, and magnification):
![Subtraction mode"](docs/images/screenshot_2.jpg?raw=true)

Vertically stacked mode:
![Stacked mode"](docs/images/screenshot_3.jpg?raw=true)

## Usage

Three defaults depend on the display, so that the window looks right on a scaled 4K monitor without any option:

- **High DPI mode is on by default on Windows.** The window is sharp (no bitmap stretching by the system) and video
  pixels are shown "1-to-1" where possible; `-w` and the saved last window size then count drawable pixels. Use
  `--no-high-dpi` to turn it off (the settings dialog has a **High DPI rendering** switch on the Display tab, a restart
  setting). `-d` / `--high-dpi` is still accepted, and is how to turn the mode on on other systems, where it is off by
  default (for example to display UHD 4K video on a Retina 5K display).
- **The UI scale is automatic.** `--ui-scale auto` (the default) uses the DPI scale of the display the window is on
  (1.5 at 150 % scaling) and follows the window when it is moved to a display with another scaling. Give a number such
  as `--ui-scale 1.25` for a fixed scale. In the settings dialog the UI scale row has an **Auto** button next to the
  stepper (the stepper shows the value in use); pressing - or + switches to a fixed value. A `ui-scale = 1.25` line
  written by an older version keeps working. Without high-DPI mode Windows already stretches the window itself, so
  the automatic scale is 1.0.
- **The window opens on the display under the mouse cursor** (the primary display when the cursor position is not
  known). `-n` / `--display-number` opens it on a given display instead. Fit to display, the last window size (shrunk
  to fit that display) and fullscreen use the same display.

    video-compare video1.mp4 video2.mp4
    video-compare --no-high-dpi --ui-scale 1.25 -n 1 video1.mp4 video2.mp4

When a stream carries no color matrix tag, one is assumed by resolution: BT.2020 NCL for HDR (PQ/HLG), BT.601
(`smpte170m`) for SD content up to 576 lines high, and BT.709 otherwise (range defaults to limited). Use
`--color-space` to override. A warning names the matrix actually assumed.

Increase bit depth to 10 bits per color component (8 bits is the default). Fidelity is increased while
performance takes a hit. Significantly reduces visible banding on systems with a higher grade display
and driver support for 30-bit color:

    video-compare -b video1.mp4 video2.mp4

In 8-bit mode, content with more than 8 bits per component (10-bit video, HDR/tone-mapped output, 16-bit images)
is quantised to 8 bits with a static 64x64 blue-noise dither instead of plain rounding. The pattern is fixed in
time and follows the frame coordinates (not the screen, so zooming and panning never re-dither), and both sides use
the identical pattern, so identical content still gives a zero difference. 8-bit sources are not dithered. Dithering
is on by default; `--no-dither` selects plain rounding, and the `Dither` / `No dither` transport chip or the `G` key
toggles it at runtime (the current position is refreshed). It has no effect with `--10-bpc`, where 16-bit samples are
rounded to 10 bits:

    video-compare --no-dither video1.mp4 video2.mp4

Use a specific window size instead of deriving the window size from the video dimensions. The video
frame will be scaled to fit. If either width or height is left out, the missing value will be calculated
from the other specified dimension so that aspect ratio is maintained. Useful for downscaling high resolution
video onto a low resolution display:

    video-compare -w 1280x720 video1.mp4 video2.mp4

Size the window to fit the usable display bounds while maintaining the video’s aspect ratio. This option adjusts
for elements like taskbars or OS menus. Ideal for maximizing the viewing area while keeping the video dimensions
proportional to the screen:

    video-compare -W video1.mp4 video2.mp4

In the settings dialog, **Window at start** (Display tab) chooses how the window is sized at the next launch: **Default**
(from the video dimensions), **Fit to display** (like `-W`) or **Last size**, which reopens the window at the size it had
when you last quit the program (the size is saved only when the program quits normally, and not while it is fullscreen,
maximised or minimised; a saved size larger than the display is shrunk to fit it). **Fullscreen** is a separate switch.
The size is saved in `settings.ini` as `last-window-size = <width>x<height>`, counted like `-w` (drawable pixels with
high-DPI mode, window units without it); `last-window-size-high-dpi` records which, and a size saved in the other units
than the next run uses (for example after switching **High DPI rendering**) is not applied once.
An explicit `-w`, `-W` or `-u` in `video-compare.opt`, `--options-file` or on the command line wins over
the saved choice for that run (and `-w` or `-W` runs do not change the saved size), and `--no-settings-file` neither
uses nor saves the size.

Interactive window resizing keeps the opened comparison content aspect ratio by default, including the bottom
transport bar height. Explicit startup/scripted window sizes and crop/filter-driven relayouts are still
respected as provided. Use `--aspect-lock off` if you want freeform manual resizing/stretching, or
`--aspect-lock window` to preserve the initial whole-window ratio.

Automatic in-buffer loop playback, triggered when the buffer fills or end-of-file is reached, streamlines
video analysis by eliminating the need for manual replay initiation (bidirectional "ping-pong" mode, `pp`, is
also available):

    video-compare -a on video1.mp4 video2.mp4

Shift the presentation time stamps of the right video instead of assuming the videos are aligned. A
positive amount has the effect of delaying the left video while negative values conversely delays the
right video. Useful when videos are slightly out of sync:

    video-compare -t 0.080 video1.mp4 video2.mp4

If an input filename contains a separated source frame token such as `F157845`, video-compare treats that
file's first decoded frame as source frame 157845. This is useful for sample encodes cut from the middle of
a film, for example `movie_master.mkv` compared with `sample-MASTER F157845.mov`; startup automatically
seeks the comparison to the first common hinted source frame.

Display videos stacked vertically at full size without a slider (`hstack` for horizontal stacking is
also supported):

    video-compare -m vstack video1.mp4 video2.mp4

Perform simpler comparison of a video with itself using double underscore (`__`) as a placeholder. This
enables tasks such as comparing the video with a time-shifted version of itself or testing various sets
of filters, without the need to enter the same, potentially long path twice:

    video-compare some/very/long/and/complicated/video/path.mp4 __

Preprocess one or both inputs via a list of FFmpeg video filters specified on the command line
(see [FFmpeg's video filters documentation](https://ffmpeg.org/ffmpeg-filters.html#Video-Filters)).
The Swiss Army knife for cropping/padding (comparing videos with different aspect ratios),
adjusting colors, deinterlacing, denoising, speeding up/slowing down, etc.:

    video-compare -l crop=iw:ih-240 -r format=gray,pad=iw+320:ih:160:0 video1.mp4 video2.mp4

For a normal two-input comparison, video-compare automatically adds a crop filter by default when it can
match mismatched source dimensions with a centered crop or detect black bars with bounded FFmpeg cropdetect.
When both decoded videos already have the same dimensions, pixel cropdetect is skipped and the videos are left
uncropped by default.
Use `--auto-crop dimension` to keep only the deterministic dimension-based crop and skip pixel cropdetect.
Use `--auto-crop off` or `--no-auto-crop` to disable automatic crop detection. `--no-auto-filters` disables
auto-crop together with the other default injected filters such as deinterlacing, display-aspect correction,
frame-rate harmonization, rotation, and color metadata normalization.

Select a demuxer that cannot be auto-detected (such as VapourSynth):

    video-compare --left-demuxer vapoursynth script.vpy video.mp4

Explicit decoder selection for the right video:

    video-compare --right-decoder h264_cuvid video1.mp4 video2.mp4

Compare an AV1 video against itself with and without film grain synthesis applied (requires `libdav1d`; `export_side_data=film_grain` disables grain synthesis during decoding):

    video-compare --right-decoder libdav1d:export_side_data=film_grain input_av1.mkv __

Set the same hardware acceleration type for both videos:

    video-compare --hwaccel cuda video1.mp4 video2.mp4

Set the hardware acceleration type for the left video only:

    video-compare --left-hwaccel videotoolbox video1.mp4 video2.mp4

HDR inputs (HDR10, HLG, HDR10+, Dolby Vision) are converted to SDR for display by one shared, static transform
that runs natively in the format converter, identically for every input. It never reads per-file HDR side data
(MaxCLL, mastering display, HDR10+/Dolby Vision metadata), so two encodes of the same source cannot be tone mapped
differently just because one of them lost a metadata tag, and it never adapts to the picture. The result then goes
through the same static blue-noise dither as before. Use `--tone-map-mode` (`-T`) to choose the transform; it is a
single value shared by all inputs:

- `mobius` (default; `auto` and `on` are aliases): the Mobius tone curve (parameter 0.35, source peak 10000 nits),
  then a BT.1886 output. An optional preview look, a brightness/contrast/gamma/saturation tweak that lifts blacks to
  about 3.7 %, is off by default (it hides shadow banding) and is switched on with `--tone-look on` (the settings
  dialog calls it "Preview look").
- `bt2390`: a standards-based mapping. BT.2408 reference white (203 nits) is the SDR scale, a BT.2390 EETF rolls the
  highlights off up to one shared source peak (`--tone-peak-nits`, default 1000), then BT.2020 is converted to BT.709
  with a luminance-preserving desaturation of out-of-gamut colors.
- `off` (shown as `PQ brut`): no tone mapping. The PQ/HLG code values are displayed as if they were SDR, through the
  normal matrix conversion. Use it to inspect the raw signal.

`--tone-exposure` shifts the exposure of all inputs by -3 to +3 EV (0.5 steps, default 0) before the tone curve; it
has no effect with `--tone-map-mode off`. HLG sources are decoded with the BT.2100 inverse OETF and OOTF for a
1000-nit display and then follow the same profile. SDR inputs pass through unchanged; non-BT.709 SDR inputs are
color-normalized unless the mode is `off`. Dolby Vision profile 5 (IPT-PQ-c2) has no usable base layer, so it is
converted to PQ BT.2020 by `libplacebo` (using the RPU, no tone mapping) before the shared transform; without
`libplacebo` in the FFmpeg build its colors are wrong and a warning is shown. When only some inputs are HDR, a
warning is shown: this is often an encode that lost its transfer tag.

    video-compare hdr_source.mkv hdr_encode.mkv
    video-compare --tone-map-mode bt2390 --tone-peak-nits 4000 hdr_source.mkv hdr_encode.mkv
    video-compare --tone-map-mode off hdr_source.mkv hdr_encode.mkv

The old `left:right` form of `--tone-map-mode` is still accepted but only the left value is used (with a warning),
and `rel` maps to `mobius` with a warning. The per-side tone options `--tone-map-curve`, `--tone-map-engine`,
`--libplacebo-map`, `--libplacebo-peak-detect`, `--libplacebo-dolbyvision`, `--boost-tone` (`-B`),
`--left-peak-nits` (`-L`) and `--right-peak-nits` (`-R`) were removed and give an error that names the replacement
(`--tone-map-mode`, `--tone-exposure`, `--tone-peak-nits`). The same keys are rejected in right video
specifications.

In the bottom status bar, the `Tone` chip cycles `PQ brut`, `SDR Mobius` and `SDR BT.2390` (click, or
right click / Shift+click to go back) and the `Expo` chip steps the exposure in 0.5 EV steps (click `+`, right
click or Shift+click `-`, wrapping at the ends; hidden in `PQ brut`). Both apply to all inputs and refresh the
current frame.

Apply common filters to both videos and extend them with additional side-specific filters using the
placeholder resolution functionality. This structure also works for demuxer, decoder, and hardware
acceleration settings:

    video-compare -i yadif,hqdn3d -l setfield=bff,__ -r __,scale=iw/2:ih/2 video1.mp4 video2.mp4

Compare a reference (left) video against multiple renditions (right) by specifying more than two input paths.
Useful for comparing a reference encode to multiple renditions (e.g. different bitrates or encoder settings),
or for comparing ground truth, input, and model output in one session. Command-line settings are shared for all
right videos, and the active right video can be switched within the UI:

    video-compare reference.mp4 rendition1.mp4 rendition2.mp4

Override any command-line option for individual right videos using the `::` separator. Global settings
apply to all right videos by default, but can be overridden per-video:

    video-compare -r yadif input.mp4 output1.mp4 \
        output2.mp4::filters=__,scale=1920:-1 \
        output3.mp4::filters=::hwaccel=videotoolbox

The above features can be combined in any order, of course. Launch `video-compare` without any arguments to
see all supported options.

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

### Basic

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

### Advanced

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
- `Ctrl+T` / `Ctrl+Shift+T`: Cycle the tone mode (PQ brut / SDR Mobius / SDR BT.2390) forward/backward for all inputs
- `Ctrl+B` / `Ctrl+Shift+B`: Exposure +/- 0.5 EV for all inputs (hidden in PQ brut)
- `Ctrl+C` / `Cmd+C`: Copy the current timestamp of the left video to the clipboard
- `Ctrl+V` / `Cmd+V`: Paste a timestamp from the clipboard and seek to that position
- `Ctrl` + `+/-`: Time-shift right video by 10 frames
- `Alt` + `+/-`: Time-shift right video by 100 frames

### Mouse Controls

Move the mouse horizontally to adjust the movable slider position.

Use the mouse wheel to zoom in/out on the pixel under the cursor. Pan the view by moving the mouse while holding down the right button.

Use the bottom timeline to seek. Click or drag the timeline for absolute time navigation. You can also left-click the video area to seek by horizontal position, matching the original quick-seek behavior.

Use the bottom transport buttons for play/pause, frame stepping, short seeks, loop mode, and active right-video switching. The Loop button cycles `OFF`, `FW` (loop forward), `BW` (loop backward, as the Play backward button) and `PP` (ping-pong).

The bottom status row shows compact comparison state, including left/right video info, active right index, current time, display mode, seek mode, seek accuracy, tone mode, exposure (not in PQ brut), playback speed, right offset, loop mode, and buffer position. Click the `Tone` chip to cycle `PQ brut`, `SDR Mobius` and `SDR BT.2390`, and the `Expo` chip to step the exposure.

When HDR content-light metadata is present, the HUD also shows compact lower-corner labels for each visible
side, such as `MaxCLL 1082 nits | MaxFALL 664 nits`. These labels are useful for spotting different HDR tags
while comparing HDR10, HDR10+, or Dolby Vision profile 8 sources. Press `3` to hide the HUD if you need a clean
image.

### Other

Hold `Ctrl` or `Shift` for smaller relative seek, playback-speed, and zoom adjustments where available.
Availability may depend on conflicts with application shortcuts or operating system bindings.

## Build

### Requirements

Requires FFmpeg headers and development libraries to be installed, along with SDL2 and
its TrueType font rendering add on (libsdl2_ttf). SDL2 version 2.0.10 or later is now
specifically required for subpixel accuracy rendering capabilities. Users may need to
upgrade their existing SDL2 installation before compiling.

On Debian GNU/Linux the required development packages can be installed via `apt`:

```sh
apt install build-essential libavformat-dev libavcodec-dev libavfilter-dev libavutil-dev libswscale-dev libswresample-dev libsdl2-dev libsdl2-ttf-dev
```

On Fedora Linux the required development packages can be installed via `dnf`:

```sh
dnf install make gcc-c++ ffmpeg-devel SDL2-devel SDL2_ttf-devel
```

### Instructions

Compile the source code via GNU Make:

```sh
make
```

The linked `video-compare` executable will be created in the repository root. To perform a system wide installation:

```sh
make install
```

Note that root privileges are required to perform this operation in most environments (hint: use e.g. `sudo`).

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

## Practical tips

### Explorer context menu (Windows)

`video-compare` can add a **Video-compare** submenu to the right-click menu of video files, for the current user only and
without administrator rights. Open the settings (**Ctrl+,**, or the gear button and **All settings...**), go to **Windows
integration** and click **Register** (the quick settings popover of the gear button also has a Register / Unregister button). **Unregister** removes it again; **Re-register** after moving `video-compare.exe` or changing the options.

The entries of the submenu:

- **Compare selected videos**: select two or more videos, right-click one and choose this entry. One window opens with the
  first file (in natural name order, so `Film 2` comes before `Film 10`) on the left and the others as right videos.
- **Set as left reference** and **Compare with left reference**: mark a video in one folder as the left side, then
  right-click a video in another folder to compare it with that reference.
- **Compare with...**: right-click a video, then choose the left video in a file dialog.

The switches sit next to their labels, with a small preview of the menu on the right. The tab also chooses whether the entries sit in the submenu or directly in the menu, which entries and which file types
(`.mkv`, `.mp4`, `.m2ts`, `.ts`, `.mov`, `.webm`, `.hevc`, and optionally `.avi`, `.h264`, `.y4m`) get them, and follows
the application icon you choose. The menu entries start `video-compare-shell.exe`, a small program shipped next to
`video-compare.exe`. It has no console window and does the work of the menu itself: it gathers the files of a
multi-selection, remembers the left reference (`left-reference.txt`, next to the settings file), shows the file dialog of
**Compare with...** and any message, then starts `video-compare.exe` once with the videos. Keep the two files in the
same folder: **Register** is refused with a message when `video-compare-shell.exe` is missing, because
`video-compare.exe` itself no longer understands the menu commands.

## Contributing

We're always looking for ways to improve and expand the tool. Your feedback and contributions are appreciated.

## Credits and licence

This is a modified version of [video-compare](https://github.com/pixop/video-compare), which was created by
Jon Frydensbjerg (pixop; email: jon@pixop.com). The upstream code is mainly based on the excellent video player
GitHub project: https://github.com/pockethook/player

The modifications (2026) are by Rafmib: the settings dialog and settings file, the bottom transport bar and
source-aware seeking, the shared HDR to SDR tone mapping options, automatic crop detection, the on-demand frame buffer
and other performance work, blue-noise dithering, selectable application icons and the interface font choice.

Third-party parts (see [licenses/THIRD-PARTY-NOTICES.txt](licenses/THIRD-PARTY-NOTICES.txt) for the licence texts):

- [FFmpeg](https://github.com/FFmpeg/FFmpeg) (decoding, filters, scaling), [SDL2](https://github.com/libsdl-org/SDL)
  and [SDL2_ttf](https://github.com/libsdl-org/SDL_ttf);
- [stb](https://github.com/nothings/stb) (`stb_image_write.h`);
- [miniz](https://github.com/richgel999/miniz) (MIT licence, `third_party/miniz.c`): unpacks the update packages in
  `video-compare-update.exe`;
- the embedded fonts Source Code Pro (SIL Open Font License 1.1) and Inter (SIL Open Font License 1.1,
  [licenses/LICENSE-Inter-OFL-1.1.txt](licenses/LICENSE-Inter-OFL-1.1.txt));
- the Mobius tone curve, after the `tonemap` filter of FFmpeg (`vf_tonemap`), and the BT.2390 EETF, after
  ITU-R BT.2390.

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
