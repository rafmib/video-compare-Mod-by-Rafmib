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
  <a href="https://github.com/rafmib/video-compare-Mod-by-Rafmib/actions/workflows/ci.yml"><img alt="CI status" src="https://img.shields.io/github/actions/workflow/status/rafmib/video-compare-Mod-by-Rafmib/ci.yml?branch=main&label=CI&style=flat-square"></a>
  <img alt="Platforms: Windows, Linux, macOS" src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-0078D6?style=flat-square">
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

**Jump to:** [Features](#features) | Install on [Windows](#install-windows) or [Linux and macOS](#install-linux-and-macos) | [Usage](#usage) | [Controls](#controls) | [Build](#build) | [Credits and licence](#credits-and-licence)

## Features

### Faster and lighter

The playback pipeline and the display path of upstream were reworked, and the fork's own features were tuned, with every
change measured before and after using the program's performance log (`VIDEO_COMPARE_PERF_LOG`) and repeatable scenarios
(`scripts/Run-PerformanceScenario.ps1`). The numbers come from those runs, mostly on 4K HEVC pairs; your gains depend on
the content and the machine.

| Area | What was measured | Before | After |
|---|---|---|---|
| Seeking | Wait for the pipeline to drain on a seek (polling replaced by wake-ups) | 10.7 ms | 0.1 ms |
| Seeking | Seek drain and preview wait, several right videos | 100 % | 75 % / 73 % |
| Auto video sync | Offset of 40 frames found from the duration hint | about 40 s (wrong offset) | 1.8 s (exact) |
| Auto video sync | Coarse pass over the left / right video | 15.0 s / 35.1 s | 7.1 s / 16.2 s |
| Display | Refresh while moving the split line, paused | 1.55 ms | 0.22 ms |
| Display | Video data uploaded per refresh, paused split | 12.4 MB | 4.7 MB |
| Display | Text textures re-created during playback | 3,740 | 777 |
| Memory | Frame allocations during playback | 100 % | 14 % |
| Memory | RAM during playback, two 3840x1608 HEVC 10-bit videos, with `--frame-buffer-on-demand` (smaller decode queues) | about 1.1 GB | about 0.8 GB |

- Seeking is asynchronous: a preview frame shows at once while the exact frame is decoded, and the window stays
  responsive during long seeks.
- Auto video sync first checks the offset suggested by the two durations, then searches nearby, and only falls back to
  the wide search when needed. It runs by itself when the opened videos have different frame rates (23.976 and 24 fps for
  example), unless `--time-shift` is given; the speed is matched too, so the same frames stay paired.
- Pixel format conversion runs on its own threads, and only the part of the picture that changed is uploaded to the GPU.
- `--frame-buffer-on-demand` keeps only the displayed frame pair in RAM instead of the 50-pair history (about 1.8 GB for
  two 3840x1608 videos); the history is rebuilt when you step backward or loop.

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
tabs. Most apply at once. A few are read when the comparison starts (10-bit output, the frame buffer, hardware decoding,
Auto by default, the black bar crop, the scope windows at start): change one and its row shows an amber **Restart** badge
and a **Restart now** button appears at the bottom of the dialog. Restart now reopens the same files with the same options
in the same window and process, with the new settings, and brings back the comparison as it was: the same frame, paused or
playing, the same right video and right offset (also one found by Auto video sync), view mode, zoom and pan. Setting the
value back to the one in use removes the badge. The window at start, fullscreen at start and high DPI rendering only apply
when the program starts (badge **Next launch**). A setting changed in the dialog wins over the command line at a restart;
the other command-line options stay. Everything is saved to a settings file that is read at start; `--no-settings-file`
ignores it.

The program keeps your choices for the next use. A setting you change with the keyboard, a status chip or the transport
bar is saved as soon as you change it, like one changed in the dialog: the display mode (`Shift+M`), the texture filter (`T`),
the input alignment filter (`I`), the tone mode (`Ctrl+T`) and its preview look, dither (`G`), the bit depth, the seek mode
and the seek accuracy. What describes the comparison in progress is not saved: zoom and pan, play and pause, the loop
button, the position, the active right video, the time shift, swap, the subtraction view, crop, the scopes and the exposure
(it depends on the content). A value given on the command line is not saved by itself; it replaces the saved one for that
run only, until you change that setting yourself. With `--no-settings-file` nothing changed with the keys is saved.

**Window at start** defaults to **Last size and position**: the window opens where you left it, with the size you left it.
The first start has nothing saved and opens as before (on the display under the mouse cursor). If the saved position is no
longer on a connected display (a monitor was unplugged or its resolution changed), the window opens on the display under the
mouse cursor as usual. `-n`, `-w`, `-W` and `-u` override the saved position and size for that run. Closing the program in
fullscreen keeps the windowed size and position it had before.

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
  and a remembered window size and position;
- selectable application icons (`--app-icon`) and a choice of interface font (`--font`);
- automatic crop detection for mismatched or letterboxed inputs (`--auto-crop`);
- source frame hints for samples cut from the middle of a film: a separated token such as `F157845` in a file name
  (`movie.mkv` against `movie-sample F157845.mkv`) makes that file's first frame source frame 157845, and the comparison
  starts at the first frame both files share;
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

## Install (Linux and macOS)

The [releases page](https://github.com/rafmib/video-compare-Mod-by-Rafmib/releases) has an archive for each system. They use
the FFmpeg and SDL2 of your system, so install those first.

- **Ubuntu 24.04, 64-bit PC**: `video-compare-<version>-linux-x86_64-ubuntu24.04.tar.gz`

  ```sh
  sudo apt-get install ffmpeg libsdl2-2.0-0 libsdl2-ttf-2.0-0
  ```

- **macOS, Apple Silicon**: `video-compare-<version>-macos-arm64.tar.gz`, with [Homebrew](https://brew.sh)

  ```sh
  brew install ffmpeg sdl2 sdl2_ttf
  ```

  The program is not code-signed, so macOS may block the first start: allow it in *System Settings > Privacy & Security*.

Then extract the archive and run `./video-compare left.mkv right.mkv` from its folder.

On another distribution, on an Intel Mac, or if the program does not start because a library is missing (each archive needs
the FFmpeg version it was built with), [build it yourself](#linux-and-macos): it takes a few commands.

The comparison program is the same as on Windows; the setup program, the Explorer menu and the built-in updater exist on
Windows only. To update, download the new archive.

The packages of Arch Linux (AUR) and Homebrew provide upstream `video-compare`, not this fork.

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
| `video-compare --hwaccel cuda source.mkv encode.mkv` | Force one hardware decoder (here CUDA) |
| `video-compare source.mkv encode.mkv` | By default (`--hwaccel auto`) the GPU decoder is used when it works for the stream (D3D11VA on Windows, VideoToolbox on macOS, VAAPI or CUDA on Linux), software otherwise; a stream the GPU cannot decode (for example HEVC 4:2:2) is reopened in multi-threaded software |
| `video-compare --hwaccel none source.mkv encode.mkv` | Always decode in software (`--left-hwaccel` and `--right-hwaccel` do it for one side) |

Run `video-compare --help` for every option. Most of them work as in upstream, whose
[README](https://github.com/pixop/video-compare#usage) has more examples (demuxers, decoders, per-video options with `::`).

<details>
<summary><b>HDR tone mapping</b></summary>

HDR inputs (HDR10, HLG, HDR10+, Dolby Vision) are converted to SDR for display by one shared, static transform, the
same for every input, so that two encodes of the same source can be compared fairly. HDR side data (MaxCLL, mastering
display, RPU) is ignored, so a missing tag cannot change the picture.

Dolby Vision profile 5 (most streaming releases without an HDR10 fallback) is the exception: its colours cannot be read without
the RPU, so the reshaping and colour matrices of the RPU are applied first, without any of its tone mapping or trims. This is done
by the program itself, on every system, and needs neither libplacebo nor Vulkan.

- `mobius` (default): the Mobius tone curve, source peak 10000 nits.
- `bt2390`: BT.2408 reference white (203 nits) and a BT.2390 roll-off up to `--tone-peak-nits`.
- `off` (shown as `Raw HDR`): no tone mapping; the PQ/HLG code values are shown as if they were SDR.

`--tone-exposure` shifts the exposure of all inputs by -3 to +3 EV. In the status bar, the `Tone` chip cycles the modes
and the `Expo` chip steps the exposure (`Ctrl+T` and `Ctrl+B` from the keyboard).

</details>

### Seek modes

Seeking has two settings, in the **Playback & seek** tab of the settings dialog and on the `Seek` and `Accuracy` chips of
the status bar (the last choice is kept for the next launch):

- **Seek mode** (`--seek-mode`, `Ctrl+F4`):
  - `responsive` (default): keeps the window responsive by reusing buffered frames when possible and by decoding only
    the active right video when several are compared.
  - `legacy`: upstream's original full-pipeline seek. It blocks more, but is a fallback if a source behaves oddly with
    responsive seeking. The accuracy setting does not apply to it.
- **Seek accuracy** (`--seek-accuracy`, `F4`), for responsive seeking:
  - `keyframe` (default, fastest): nearby paused jumps reuse the frame buffer; longer jumps show the closest
    synchronized keyframe (with a `Syncing...` overlay) without refining to the exact frame. Container keyframe indexes
    are primed when available.
  - `hybrid`: shows a fast preview after a longer seek, then refines to the exact requested frame.
  - `exact`: waits until both sides land on the requested frame; the most precise, and the slowest.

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

Press `H` in the program for the help panel: one tab per group of controls, with the keys drawn as keycaps. `Up` / `Down`,
`Tab` or a click change the tab, `H` or `Escape` close it. `video-compare --show-controls` prints the same groups in the
console. `Ctrl+,` opens the settings dialog (see [Settings dialog and quick settings](#settings-dialog-and-quick-settings)).

<p align="center">
  <img src="docs/media/help-panel.jpg" alt="The help panel over the playing comparison: the Crop and capture tab, with each key drawn as a keycap" width="800">
</p>

The same groups, folded:

<details>
<summary><b>Playback &amp; frames</b> (8)</summary>

| Keys | Action |
| --- | --- |
| `Space` | Play or pause |
| `,` | Toggle the back-and-forth (ping-pong) loop over the frames in the buffer |
| `.` | Toggle the forward-only loop over the frames in the buffer |
| `J` / `L` | Slower / faster playback (hold Ctrl or Shift for smaller steps) |
| `A` / `D` | Previous / next frame in the buffer |
| `Shift+D` | Decode and advance one frame |
| `Shift+A` | Seek to the previous frame (best with intra-frame formats) |
| `Ctrl+Shift+D` / `Ctrl+Shift+A` | Seek to the next / previous keyframe |

</details>

<details>
<summary><b>Seeking</b> (8)</summary>

Clicking the timeline or the video area seeks too (see Mouse).

| Keys | Action |
| --- | --- |
| `Left arrow` / `Right arrow` | Seek 1 second backward / forward |
| `Down arrow` / `Up arrow` | Seek 10 seconds backward / forward |
| `Page down` / `Page up` | Seek 600 seconds backward / forward |
| `Ctrl` / `Shift` | Hold with the keys above for seeks four times smaller |
| `Ctrl+C` | Copy the timestamp of the left video to the clipboard (Cmd+C on macOS) |
| `Ctrl+V` | Paste a timestamp from the clipboard and seek exactly to that frame (Cmd+V on macOS) |
| `F4` / `Shift+F4` | Cycle the seek accuracy forward / backward |
| `Ctrl+F4` | Toggle the responsive / legacy seek mode |

</details>

<details>
<summary><b>Zoom &amp; view</b> (6)</summary>

The mouse wheel zooms on the pixel under the cursor, and the right button pans (see Mouse).

| Keys | Action |
| --- | --- |
| `4` | Zoom to 1:1 pixels |
| `5..9` | Zoom to 50%, 100%, 200%, 400% or 800% |
| `Shift+4..9` | Physical pixel scale from 25% to 800% |
| `Z` / `C` | Hold to magnify the area around the cursor in the lower-left / lower-right corner |
| `E` | Re-center the view around the mouse position |
| `R` | Re-center the view and reset the zoom to 100% (x1) |

</details>

<details>
<summary><b>Layout &amp; window</b> (7)</summary>

| Keys | Action |
| --- | --- |
| `Shift+M` / `Ctrl+Shift+M` | Cycle the display mode (split, vertical stack, horizontal stack) forward / backward |
| `Shift+S` / `Ctrl+Shift+S` | Cycle the aspect view mode forward / backward |
| `W` | Fit and center the window to the current video view |
| `Shift+W` | Restore the saved window size |
| `Ctrl+W` | Restore the window size of the start |
| `Ctrl+Shift+W` | Save the current window size |
| `Alt+Enter` | Toggle fullscreen |

</details>

<details>
<summary><b>Comparison</b> (10)</summary>

| Keys | Action |
| --- | --- |
| `S` | Swap the left and right videos |
| `Tab` / `Shift+Tab` | Next / previous right video |
| `Ctrl+Shift+1..0` | Switch directly to right video 1 to 10 |
| `1` / `2` | Hide or show the left / right video |
| `0` | Toggle the subtraction (difference) view |
| `Y` / `Shift+Y` | Cycle the subtraction mode forward / backward |
| `U` | Toggle the luminance-only subtraction |
| `+` / `-` | Time-shift the right video by 1 frame forward / backward |
| `Ctrl++` / `Ctrl+-` | Time-shift the right video by 10 frames |
| `Alt++` / `Alt+-` | Time-shift the right video by 100 frames |

</details>

<details>
<summary><b>Color &amp; HDR</b> (5)</summary>

The tone mode, dither, texture filter and input alignment are remembered for the next use.

| Keys | Action |
| --- | --- |
| `Ctrl+T` / `Ctrl+Shift+T` | Cycle the tone mode (Raw HDR, SDR Mobius, SDR BT.2390) forward / backward, for all inputs |
| `Ctrl+B` / `Ctrl+Shift+B` | Raise / lower the exposure by 0.5 EV for all inputs (hidden in Raw HDR) |
| `G` | Toggle the static blue-noise dither for the 8-bit display path |
| `T` | Toggle nearest-neighbor / bilinear video texture filtering |
| `I` | Toggle fast / high-quality resizing for input alignment |

</details>

<details>
<summary><b>Scopes &amp; measures</b> (7)</summary>

| Keys | Action |
| --- | --- |
| `F1` / `Shift+1` | Toggle the histogram window |
| `F2` / `Shift+2` | Toggle the vectorscope window |
| `F3` / `Shift+3` | Toggle the waveform window |
| `M` | Print the image similarity metrics to the console |
| `P` | Print the mouse position and the pixel value under the cursor to the console |
| `X` | Hold to show the video frame rate and the UI update rate (FPS) |
| `Shift+X` | Print the display state to the console |

</details>

<details>
<summary><b>Crop &amp; capture</b> (9)</summary>

After a crop or region key, drag with the left mouse button over the video to select the area.

| Keys | Action |
| --- | --- |
| `Shift+L` | Crop the left video interactively |
| `Shift+R` | Crop the right video interactively |
| `Shift+B` | Crop both videos to the same area |
| `Ctrl+L` / `Ctrl+R` | Clear the crop of the left / right video |
| `Ctrl+Shift+L` | Copy the left crop to all right videos |
| `Ctrl+Shift+R` | Copy the right crop to the left video |
| `Backspace` | Undo the last crop operation |
| `F` | Save both frames and the on-screen content as PNG images |
| `Shift+F` | Select a region and save the cutouts as PNG images |

</details>

<details>
<summary><b>Interface</b> (5)</summary>

Press H or Escape to close this help.

| Keys | Action |
| --- | --- |
| `H` | Show or hide this help |
| `V` | Toggle the video info overlay |
| `3` | Hide or show the HUD and the bottom transport bar |
| `Ctrl+,` | Open or close the settings dialog |
| `Escape` | Quit |

</details>

### Mouse controls

The help panel lists these in its **Mouse** tab.

Move the mouse horizontally to adjust the movable slider position.

Scroll the mouse wheel up to zoom in and down to zoom out, on the pixel under the cursor. Pan the view by moving the mouse while holding down the right button.

Use the bottom timeline to seek. Click or drag the timeline for absolute time navigation. You can also left-click the video area to seek by horizontal position, matching the original quick-seek behavior.

Use the bottom transport buttons for play/pause, frame stepping, short seeks, loop mode, and active right-video switching. The Loop button cycles `OFF`, `FW` (loop forward), `BW` (loop backward, as the Play backward button) and `PP` (ping-pong).

The bottom status row shows compact comparison state, including left/right video info, active right index, current time, display mode, seek mode, seek accuracy, tone mode, exposure (not in Raw HDR), playback speed, right offset, loop mode, and buffer position. Click the `Tone` chip to cycle `Raw HDR`, `SDR Mobius` and `SDR BT.2390`, and the `Expo` chip to step the exposure; a right-click on a chip steps backward.

When HDR content-light metadata is present, the HUD also shows compact lower-corner labels for each visible
side, such as `MaxCLL 1082 nits | MaxFALL 664 nits`. These labels are useful for spotting different HDR tags
while comparing HDR10, HDR10+, or Dolby Vision profile 8 sources. Press `3` to hide the HUD if you need a clean
image.

### Other

Hold `Ctrl` or `Shift` for smaller relative seek, playback-speed, and zoom adjustments where available.
Availability may depend on conflicts with application shortcuts or operating system bindings.

## Build

Every change is built and tested on Windows, Ubuntu 24.04 and macOS (Apple Silicon) by GitHub Actions.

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

### Linux and macOS

Install the compiler and the libraries, on Ubuntu 24.04 or Debian:

```sh
sudo apt-get install build-essential libavformat-dev libavcodec-dev libavfilter-dev libavutil-dev \
  libswscale-dev libswresample-dev libsdl2-dev libsdl2-ttf-dev
```

or on macOS with [Homebrew](https://brew.sh):

```sh
brew install ffmpeg sdl2 sdl2_ttf
```

then build and start the program from the repository root:

```sh
make -j8
./video-compare left.mkv right.mkv
```

`make check` runs the unit tests and `make integration` the integration tests (they need the `ffmpeg` command).

## Notes

1. Audio playback is not supported.
2. Keep time-shifts below a few seconds for the best experience.
3. Runtime mode changes show a temporary on-screen message with the new setting. Tone mode and exposure shortcuts apply to all inputs and refresh the current position so paused comparisons update immediately.
4. The frame buffer holds `--frame-buffer-size` (default 50) RGB frame pairs, which costs about 37 MB per pair for two 3840x1608 videos in 8-bit mode (twice that with `--10-bpc`). Use `--frame-buffer-on-demand` to keep only the displayed frame in RAM: pressing `A`, play-backward, or starting an in-buffer loop then shows `Building frame history...` for a few seconds while the history is re-decoded with an exact seek, and resuming playback or seeking releases it again. This option cannot be combined with `--auto-loop-mode`.
   In this mode the decoded, filtered, and converted pipeline queues also default to one frame per side, and the converted-frame reuse pool is disabled, so the RAM-saving behavior applies to the whole pipeline. Set `VIDEO_COMPARE_DECODED_FRAME_QUEUE_SIZE`, `VIDEO_COMPARE_FILTERED_FRAME_QUEUE_SIZE`, `VIDEO_COMPARE_CONVERTED_FRAME_QUEUE_SIZE`, or `VIDEO_COMPARE_CONVERTED_FRAME_POOL_SIZE` when a deliberate throughput/memory trade-off is needed.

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
