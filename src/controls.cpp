#include "controls.h"
#include <algorithm>

static const std::vector<ControlSection> control_sections{
    {"Playback & frames",
     {{"Space", "Play or pause"},
      {",", "Toggle the back-and-forth (ping-pong) loop over the frames in the buffer"},
      {".", "Toggle the forward-only loop over the frames in the buffer"},
      {"J / L", "Slower / faster playback (hold Ctrl or Shift for smaller steps)"},
      {"A / D", "Previous / next frame in the buffer"},
      {"Shift+D", "Decode and advance one frame"},
      {"Shift+A", "Seek to the previous frame (best with intra-frame formats)"},
      {"Ctrl+Shift+D / Ctrl+Shift+A", "Seek to the next / previous keyframe"}},
     ""},
    {"Seeking",
     {{"Left arrow / Right arrow", "Seek 1 second backward / forward"},
      {"Down arrow / Up arrow", "Seek 10 seconds backward / forward"},
      {"Page down / Page up", "Seek 600 seconds backward / forward"},
      {"Ctrl / Shift", "Hold with the keys above for seeks four times smaller"},
      {"Ctrl+C", "Copy the timestamp of the left video to the clipboard (Cmd+C on macOS)"},
      {"Ctrl+V", "Paste a timestamp from the clipboard and seek exactly to that frame (Cmd+V on macOS)"},
      {"F4 / Shift+F4", "Cycle the seek accuracy forward / backward"},
      {"Ctrl+F4", "Toggle the responsive / legacy seek mode"}},
     "Clicking the timeline or the video area seeks too (see Mouse)."},
    {"Zoom & view",
     {{"4", "Zoom to 1:1 pixels"},
      {"5..9", "Zoom to 50%, 100%, 200%, 400% or 800%"},
      {"Shift+4..9", "Physical pixel scale from 25% to 800%"},
      {"Z / C", "Hold to magnify the area around the cursor in the lower-left / lower-right corner"},
      {"E", "Re-center the view around the mouse position"},
      {"R", "Re-center the view and reset the zoom to 100% (x1)"}},
     "The mouse wheel zooms on the pixel under the cursor, and the right button pans (see Mouse)."},
    {"Layout & window",
     {{"Shift+M / Ctrl+Shift+M", "Cycle the display mode (split, vertical stack, horizontal stack) forward / backward"},
      {"Shift+S / Ctrl+Shift+S", "Cycle the aspect view mode forward / backward"},
      {"W", "Fit and center the window to the current video view"},
      {"Shift+W", "Restore the saved window size"},
      {"Ctrl+W", "Restore the window size of the start"},
      {"Ctrl+Shift+W", "Save the current window size"},
      {"Alt+Enter", "Toggle fullscreen"}},
     ""},
    {"Comparison",
     {{"S", "Swap the left and right videos"},
      {"Tab / Shift+Tab", "Next / previous right video"},
      {"Ctrl+Shift+1..0", "Switch directly to right video 1 to 10"},
      {"1 / 2", "Hide or show the left / right video"},
      {"0", "Toggle the subtraction (difference) view"},
      {"Y / Shift+Y", "Cycle the subtraction mode forward / backward"},
      {"U", "Toggle the luminance-only subtraction"},
      {"+ / -", "Time-shift the right video by 1 frame forward / backward"},
      {"Ctrl++ / Ctrl+-", "Time-shift the right video by 10 frames"},
      {"Alt++ / Alt+-", "Time-shift the right video by 100 frames"}},
     ""},
    {"Color & HDR",
     {{"Ctrl+T / Ctrl+Shift+T", "Cycle the tone mode (Raw HDR, SDR Mobius, SDR BT.2390) forward / backward, for all inputs"},
      {"Ctrl+B / Ctrl+Shift+B", "Raise / lower the exposure by 0.5 EV for all inputs (hidden in Raw HDR)"},
      {"G", "Toggle the static blue-noise dither for the 8-bit display path"},
      {"T", "Toggle nearest-neighbor / bilinear video texture filtering"},
      {"I", "Toggle fast / high-quality resizing for input alignment"}},
     "The tone mode, dither, texture filter and input alignment are remembered for the next use."},
    {"Scopes & measures",
     {{"F1 / Shift+1", "Toggle the histogram window"},
      {"F2 / Shift+2", "Toggle the vectorscope window"},
      {"F3 / Shift+3", "Toggle the waveform window"},
      {"M", "Print the image similarity metrics to the console"},
      {"P", "Print the mouse position and the pixel value under the cursor to the console"},
      {"X", "Hold to show the video frame rate and the UI update rate (FPS)"},
      {"Shift+X", "Print the display state to the console"}},
     ""},
    {"Crop & capture",
     {{"Shift+L", "Crop the left video interactively"},
      {"Shift+R", "Crop the right video interactively"},
      {"Shift+B", "Crop both videos to the same area"},
      {"Ctrl+L / Ctrl+R", "Clear the crop of the left / right video"},
      {"Ctrl+Shift+L", "Copy the left crop to all right videos"},
      {"Ctrl+Shift+R", "Copy the right crop to the left video"},
      {"Backspace", "Undo the last crop operation"},
      {"F", "Save both frames and the on-screen content as PNG images"},
      {"Shift+F", "Select a region and save the cutouts as PNG images"}},
     "After a crop or region key, drag with the left mouse button over the video to select the area."},
    {"Mouse",
     {{"Mouse move", "Move the split line (the movable slider) between the two videos"},
      {"Wheel", "Zoom in (up) or out (down) on the pixel under the cursor; hold Ctrl or Shift for smaller steps"},
      {"Right drag", "Pan the view"},
      {"Left click", "Click the video area to seek by horizontal position"},
      {"Timeline", "Click or drag the bottom timeline to seek to an absolute time"},
      {"Transport buttons", "Play/pause, frame stepping, short seeks, loop mode, auto video sync and active right video"},
      {"Gear button", "Open the quick settings; All settings... opens the settings dialog"},
      {"Tone / Expo", "Click a status chip to cycle the tone mode or step the exposure; right-click steps back"}},
     ""},
    {"Interface",
     {{"H", "Show or hide this help"},
      {"V", "Toggle the video info overlay"},
      {"3", "Hide or show the HUD and the bottom transport bar"},
      {"Ctrl+,", "Open or close the settings dialog"},
      {"Escape", "Quit"}},
     "Press H or Escape to close this help."}};

const std::vector<ControlSection>& get_control_sections() {
  return control_sections;
}

std::vector<std::vector<std::string>> parse_key_chips(const std::string& key) {
  static const std::string SEPARATOR = " / ";
  std::vector<std::vector<std::string>> alternatives;
  size_t start = 0;
  while (start <= key.size()) {
    size_t end = key.find(SEPARATOR, start);
    if (end == std::string::npos) {
      end = key.size();
    }
    const std::string combination = key.substr(start, end - start);
    std::vector<std::string> keys;
    size_t at = 0;
    while (at < combination.size()) {
      // A '+' at the start of a token is the key itself: the search for the next separator begins one character later.
      size_t plus = combination.find('+', at + 1);
      if (plus == std::string::npos) {
        plus = combination.size();
      }
      keys.push_back(combination.substr(at, plus - at));
      at = plus + 1;
    }
    if (!keys.empty()) {
      alternatives.push_back(keys);
    }
    start = end + SEPARATOR.size();
  }
  return alternatives;
}

namespace {

// Appends `text` wrapped at `width` characters, every line after `indent` spaces; `first_prefix` replaces the indent on the first line.
void append_wrapped(std::string* out, const std::string& first_prefix, const std::string& indent, const std::string& text, size_t width) {
  std::string line = first_prefix;
  bool line_has_word = false;
  size_t at = 0;
  while (at < text.size()) {
    size_t space = text.find(' ', at);
    if (space == std::string::npos) {
      space = text.size();
    }
    const std::string word = text.substr(at, space - at);
    if (line_has_word && line.size() + 1 + word.size() > width) {
      *out += line + "\n";
      line = indent;
      line_has_word = false;
    }
    line += (line_has_word ? " " : "") + word;
    line_has_word = true;
    at = space + 1;
  }
  *out += line + "\n";
}

}  // namespace

std::string format_controls_text(const size_t width) {
  const auto& sections = get_control_sections();
  size_t key_width = 0;
  for (const ControlSection& section : sections) {
    for (const ControlEntry& entry : section.entries) {
      key_width = std::max(key_width, entry.key.size());
    }
  }
  // One column for every group, so the descriptions line up from one group to the next. Very long combinations fit in the same column.
  key_width = std::min<size_t>(key_width, 30);

  std::string text;
  for (size_t i = 0; i < sections.size(); ++i) {
    const ControlSection& section = sections[i];
    text += section.title + ":\n";
    if (!section.note.empty()) {
      append_wrapped(&text, "  ", "  ", section.note, width);
    }
    text += "\n";
    const std::string indent(2 + key_width + 2, ' ');
    for (const ControlEntry& entry : section.entries) {
      std::string key = entry.key;
      key.resize(std::max(key.size(), key_width), ' ');
      append_wrapped(&text, "  " + key + "  ", indent, entry.description, width);
    }
    if (i + 1 < sections.size()) {
      text += "\n";
    }
  }
  return text;
}
