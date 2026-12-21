#include "settings_dialog.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include "dialog_palette.h"
#include "display_scale.h"
#include "font_selection.h"
#include "tone_map.h"

namespace {

// ---- Colours ----
// (shared with the help panel)
using namespace dialog_palette;

// The file picker and "open folder" exist on Windows only (see shell_actions.h); elsewhere the About tab hides the Open folder button.
#ifdef _WIN32
constexpr bool NATIVE_SHELL_ACTIONS = true;
#else
constexpr bool NATIVE_SHELL_ACTIONS = false;
#endif

constexpr int DIALOG_W = 900;
constexpr int DIALOG_H = 620;
constexpr int HEADER_H = 48;
constexpr int TAB_COLUMN_W = 180;
constexpr int FOOTER_H = 52;
constexpr int SCREEN_MARGIN = 24;  // pixels, not scaled
constexpr int ROW_H = 46;
constexpr int SECTION_H = 28;
constexpr int NOTE_H = 36;
// Windows integration tab: the controls start in one column next to the labels, and the menu preview sits right of the entry switches.
constexpr int WINDOWS_CONTROL_COLUMN = 280;
constexpr int PREVIEW_GAP = 24;
constexpr int PREVIEW_MIN_W = 150;

SDL_Color with_alpha(SDL_Color color, Uint8 alpha) {
  color.a = alpha;
  return color;
}

SDL_Color lighten(SDL_Color color, int amount) {
  color.r = static_cast<Uint8>(std::min(255, color.r + amount));
  color.g = static_cast<Uint8>(std::min(255, color.g + amount));
  color.b = static_cast<Uint8>(std::min(255, color.b + amount));
  return color;
}

bool inside(const SDL_Rect& rect, int x, int y) {
  return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

std::vector<SettingDescriptor> build_descriptors() {
  std::vector<SettingDescriptor> list;
  auto choice = [&](SettingId id, SettingsTab tab, const char* section, const char* label, const char* hint, const char* key, std::vector<std::string> choices, std::vector<std::string> values, const char* default_value) {
    SettingDescriptor d;
    d.id = id;
    d.tab = tab;
    d.section = section;
    d.label = label;
    d.hint = hint;
    d.kind = SettingKind::Choice;
    d.key = key;
    d.choices = std::move(choices);
    d.choice_values = std::move(values);
    d.default_value = default_value;
    list.push_back(d);
  };
  auto toggle = [&](SettingId id, SettingsTab tab, const char* section, const char* label, const char* hint, const char* key, const char* default_value) {
    SettingDescriptor d;
    d.id = id;
    d.tab = tab;
    d.section = section;
    d.label = label;
    d.hint = hint;
    d.kind = SettingKind::Toggle;
    d.key = key;
    d.choice_values = {"off", "on"};
    d.default_value = default_value;
    list.push_back(d);
  };
  auto group_toggle = [&](SettingId id, SettingsTab tab, const char* section, const char* group, const char* group_label, const char* group_hint, const char* button_label, const char* key, bool live) {
    SettingDescriptor d;
    d.id = id;
    d.tab = tab;
    d.section = section;
    d.label = button_label;
    d.kind = SettingKind::Toggle;
    d.key = key;
    d.choice_values = {"off", "on"};
    d.default_value = "off";
    d.live = live;
    d.group = group;
    d.group_label = group_label;
    d.group_hint = group_hint;
    d.button_label = button_label;
    list.push_back(d);
  };
  auto action = [&](SettingId id, const char* section, const char* label, const char* hint, const std::string& button_label) {
    SettingDescriptor d;
    d.id = id;
    d.tab = SettingsTab::About;
    d.section = section;
    d.label = label;
    d.hint = hint;
    d.kind = SettingKind::Button;
    d.live = false;
    d.button_label = button_label;
    list.push_back(d);
  };
  auto stepper = [&](SettingId id, SettingsTab tab, const char* section, const char* label, const char* hint, const char* key, double step, double min_value, double max_value, int decimals, const char* unit, bool skip_zero,
                     const char* default_value) {
    SettingDescriptor d;
    d.id = id;
    d.tab = tab;
    d.section = section;
    d.label = label;
    d.hint = hint;
    d.kind = SettingKind::Stepper;
    d.key = key;
    d.step = step;
    d.min_value = min_value;
    d.max_value = max_value;
    d.decimals = decimals;
    d.unit = unit;
    d.skip_zero = skip_zero;
    d.default_value = default_value;
    list.push_back(d);
  };

  // Display tab
  choice(SettingId::DisplayMode, SettingsTab::Display, "LAYOUT", "Display mode", "Split line, or the videos stacked", "display-mode", {"Split", "V-stack", "H-stack"}, {"split", "vstack", "hstack"}, "split");
  choice(SettingId::AspectLock, SettingsTab::Display, "LAYOUT", "Aspect lock while resizing", "What keeps its ratio when you resize", "aspect-lock", {"Content", "Window", "Off"}, {"content", "window", "off"}, "content");
  choice(SettingId::WindowSizeAtStart, SettingsTab::Display, "LAYOUT", "Window at start", "At the next launch", "window-size-at-start", {"Default", "Fit to display", "Last size and position"}, {"default", "fit", "last"}, "last");
  list.back().live = false;
  toggle(SettingId::StartFullscreen, SettingsTab::Display, "LAYOUT", "Fullscreen at start", "", "fullscreen", "off");
  list.back().live = false;
  list.back().joins_previous_row = true;
  list.back().button_label = "Fullscreen";
  toggle(SettingId::HighDpi, SettingsTab::Display, "INTERFACE", "High DPI rendering", "Sharp text on scaled displays", "high-dpi", display_scale::kHighDpiByDefault ? "on" : "off");
  list.back().live = false;
  stepper(SettingId::UiScale, SettingsTab::Display, "INTERFACE", "UI scale", "Auto follows the display scaling", "ui-scale", 0.25, 0.5, 3.0, 2, "x", false, "auto");
  list.back().auto_button = "Auto";
  {
    // Segoe UI is offered only where its files exist (Windows); the picker button comes last.
    const bool segoe = segoe_ui_available();
    std::vector<std::string> labels;
    std::vector<std::string> values;
    if (segoe) {
      labels.push_back("Segoe UI");
      values.push_back("segoe");
    }
    labels.push_back("Inter");
    values.push_back("inter");
    labels.push_back("Source Code Pro");
    values.push_back("scp");
    labels.push_back("Custom file" "…");  // the ellipsis becomes three dots when the font has no glyph for it
    values.push_back("custom");
    choice(SettingId::InterfaceFont, SettingsTab::Display, "INTERFACE", "Interface font", "Time and rates stay monospace", "font", labels, values, segoe ? "segoe" : "scp");
    list.back().reselect_value = "custom";
  }
  {
    SettingDescriptor d;
    d.id = SettingId::AppIcon;
    d.tab = SettingsTab::Display;
    d.section = "INTERFACE";
    d.label = "Application icon";
    d.hint = "Window and taskbar icon";
    d.kind = SettingKind::IconChoice;
    d.key = "app-icon";
    d.choices = {"Split", "Loupe", "Pixels", "Diagonal"};
    d.choice_values = {"split", "loupe", "pixels", "diagonal"};
    d.default_value = "split";
    list.push_back(d);
  }
  choice(SettingId::TextureFiltering, SettingsTab::Display, "VIDEO", "Video texture filtering", "How the video is scaled on screen", "bilinear-texture", {"Nearest", "Bilinear"}, {"off", "on"}, "off");
  choice(SettingId::InputAlignment, SettingsTab::Display, "VIDEO", "Input alignment scaling", "Resize filter for inputs of other sizes", "fast-alignment", {"High quality", "Fast"}, {"off", "on"}, "off");

  // Tone & color tab
  choice(SettingId::ToneMode, SettingsTab::ToneColor, "HDR TO SDR", "Tone mapping", "HDR to SDR conversion for display", "tone-map-mode", {"Mobius", "BT.2390", "Off (raw HDR)"}, {"mobius", "bt2390", "off"}, "mobius");
  stepper(SettingId::ToneExposure, SettingsTab::ToneColor, "HDR TO SDR", "Exposure", "Brightness of the SDR picture", "tone-exposure", 0.5, TONE_EXPOSURE_MIN_EV, TONE_EXPOSURE_MAX_EV, 1, " EV", false, "0.0");
  stepper(SettingId::TonePeakNits, SettingsTab::ToneColor, "HDR TO SDR", "Source peak for BT.2390", "Peak brightness of the HDR source", "tone-peak-nits", 100.0, 100.0, 10000.0, 0, " nits", false, "1000");
  toggle(SettingId::ToneLook, SettingsTab::ToneColor, "HDR TO SDR", "Preview look", "Brightness, contrast and saturation tweak", "tone-look", "off");
  toggle(SettingId::TenBpc, SettingsTab::ToneColor, "BIT DEPTH", "10 bits per component", "Use a 10-bit display path instead of 8 bits", "10-bpc", "off");
  list.back().live = false;
  toggle(SettingId::Dither, SettingsTab::ToneColor, "BIT DEPTH", "Blue-noise dither to 8 bits", "Hides banding when reducing to 8 bits", "dither", "on");

  // Playback & seek tab
  choice(SettingId::SeekMode, SettingsTab::Playback, "SEEKING", "Seek mode", "Responsive, or the original behaviour", "seek-mode", {"Responsive", "Legacy"}, {"responsive", "legacy"}, "responsive");
  choice(SettingId::SeekAccuracy, SettingsTab::Playback, "SEEKING", "Seek accuracy", "Where a seek lands", "seek-accuracy", {"Keyframe", "Hybrid", "Exact"}, {"keyframe", "hybrid", "exact"}, "keyframe");
  choice(SettingId::AutoLoop, SettingsTab::Playback, "LOOPING", "Auto-loop at start", "Starts a loop once the buffer is full", "auto-loop-mode", {"Off", "Forward", "Ping-pong"}, {"off", "on", "pp"}, "off");
  // The loop playing now (the transport bar's Loop button, same four states and order): popover only.
  choice(SettingId::LoopNow, SettingsTab::Playback, "LOOPING", "Loop", "The in-buffer loop playing now", "", {"Off", "Forward", "Backward", "Ping-pong"}, {"off", "fw", "bw", "pp"}, "off");
  list.back().session = true;
  list.back().no_badge = true;
  stepper(SettingId::WheelSensitivity, SettingsTab::Playback, "MOUSE", "Mouse wheel zoom sensitivity", "Negative values invert the wheel", "wheel-sensitivity", 0.1, -5.0, 5.0, 1, "", true, "1.0");

  choice(SettingId::AutoCrop, SettingsTab::Playback, "BLACK BARS", "Automatic black bar crop", "Detects black bars and crops them", "auto-crop", {"Auto", "Dimension", "Off"}, {"auto", "dimension", "off"}, "auto");
  list.back().live = false;

  // Performance tab
  toggle(SettingId::ShowRates, SettingsTab::Performance, "STATISTICS", "Show frame and UI rates", "Keeps the X key message on screen", "show-rates", "off");
  stepper(SettingId::FrameBufferSize, SettingsTab::Performance, "FRAME BUFFER", "Frame buffer size", "Frames kept for stepping back and looping", "frame-buffer-size", 10.0, 10.0, 500.0, 0, "", false, "50");
  list.back().live = false;
  toggle(SettingId::FrameBufferOnDemand, SettingsTab::Performance, "FRAME BUFFER", "Rebuild history on demand", "Keeps one frame in RAM and re-decodes to step back", "frame-buffer-on-demand", "off");
  list.back().live = false;
  choice(SettingId::HwAccel, SettingsTab::Performance, "DECODING", "Hardware decoding", "Auto uses the GPU when it can; None is software", "hwaccel", {"None", "Auto", "CUDA", "D3D11VA"}, {"none", "auto", "cuda", "d3d11va"}, "auto");
  list.back().live = false;
  {
    // Read-only: no button, no key. The text and the dot come from the snapshot (set_hw_decoder_snapshot).
    SettingDescriptor d;
    d.id = SettingId::HwDecoderInUse;
    d.tab = SettingsTab::Performance;
    d.section = "DECODING";
    d.label = "In use now";
    d.hint = "This session; the choice above applies after a restart";
    d.kind = SettingKind::Button;
    d.live = false;
    d.no_badge = true;
    list.push_back(d);
  }
  group_toggle(SettingId::HistogramWindow, SettingsTab::Performance, "SCOPES", "scope-windows", "Scope windows at start", "Always-on-top windows, opened when the comparison starts", "Histogram", "histogram-window", false);
  group_toggle(SettingId::VectorscopeWindow, SettingsTab::Performance, "SCOPES", "scope-windows", "Scope windows at start", "Always-on-top windows, opened when the comparison starts", "Vectorscope", "vectorscope-window", false);
  group_toggle(SettingId::WaveformWindow, SettingsTab::Performance, "SCOPES", "scope-windows", "Scope windows at start", "Always-on-top windows, opened when the comparison starts", "Waveform", "waveform-window", false);

  // Windows integration tab: the Explorer context menu. Nothing here is Live or Restart (no badge): the choices are saved at once and
  // written to the registry when the menu is registered again. The status row and its button texts come from the snapshot.
  {
    const std::string registration_hint = "For the current user, no administrator rights needed.\nRe-register after moving video-compare.exe or changing the options below.";
    auto registration_button = [&](SettingId id, const char* label) {
      SettingDescriptor d;
      d.id = id;
      d.tab = SettingsTab::Windows;
      d.section = "REGISTRATION";
      d.label = "Explorer menu";
      d.kind = SettingKind::Button;
      d.live = false;
      d.no_badge = true;
      d.group = "explorer-registration";
      d.group_label = "Not registered";
      d.group_hint = registration_hint;
      d.button_label = label;
      d.control_column = -1;
      list.push_back(d);
    };
    registration_button(SettingId::ExplorerRegister, "Register");
    registration_button(SettingId::ExplorerUnregister, "Unregister");

    auto entry_toggle = [&](SettingId id, const char* label, const char* hint) {
      toggle(id, SettingsTab::Windows, "MENU ENTRIES", label, hint, "", "on");
      list.back().no_badge = true;
      list.back().control_column = WINDOWS_CONTROL_COLUMN;
    };
    entry_toggle(SettingId::ExplorerEntryCompare, "Compare selected videos", "Two or more videos in one window");
    entry_toggle(SettingId::ExplorerEntryLeftRef, "Left reference", "Set a left video, compare with it");
    entry_toggle(SettingId::ExplorerEntryCompareWith, "Compare with" "…", "Choose the left video in a dialog");

    choice(SettingId::ExplorerPlacement, SettingsTab::Windows, "PLACEMENT", "Placement", "Where the entries appear", "explorer-placement", {"Top level", "Video-compare submenu"}, {"top", "submenu"}, "submenu");
    list.back().no_badge = true;
    list.back().control_column = WINDOWS_CONTROL_COLUMN;

    const char* const extensions[10] = {".mkv", ".mp4", ".m2ts", ".ts", ".mov", ".webm", ".hevc", ".avi", ".h264", ".y4m"};
    for (int i = 0; i < 10; ++i) {
      SettingDescriptor d;
      d.id = static_cast<SettingId>(static_cast<int>(SettingId::ExplorerExtMkv) + i);
      d.tab = SettingsTab::Windows;
      d.section = "FILE TYPES";
      d.label = extensions[i];
      d.kind = SettingKind::Toggle;
      d.choice_values = {"off", "on"};
      d.default_value = i < 7 ? "on" : "off";
      d.no_badge = true;
      d.group = i < 7 ? "explorer-file-types" : "explorer-more-types";
      d.group_label = i < 7 ? "File types" : "More file types";
      d.group_hint = i < 7 ? "Videos that get the menu" : "Less common videos";
      d.button_label = extensions[i];
      d.control_column = WINDOWS_CONTROL_COLUMN;
      list.push_back(d);
    }
  }

  // About tab: the texts of the first three rows come from the snapshot (version, libraries, settings file path).
  action(SettingId::AboutCopyVersion, "VERSION", "video-compare", "", "Copy");
  // Updates (Windows installed or portable copies; the texts, the dot and the button texts come from the snapshot).
  {
    auto update_button = [&](SettingId id, const char* label) {
      SettingDescriptor d;
      d.id = id;
      d.tab = SettingsTab::About;
      d.section = "UPDATES";
      d.label = "Updates";
      d.kind = SettingKind::Button;
      d.live = false;
      d.no_badge = true;
      d.group = "about-update";
      d.group_label = "Updates";
      d.group_hint = "";
      d.button_label = label;
      list.push_back(d);
    };
    update_button(SettingId::AboutUpdateCheck, "Check now");
    update_button(SettingId::AboutUpdateInstall, "Install");
  }
  toggle(SettingId::UpdateAuto, SettingsTab::About, "UPDATES", "Check for updates automatically", "Once a day; nothing is downloaded until you click Install", "check-updates", "on");
  list.back().no_badge = true;
  action(SettingId::AboutSettingsFolder, "SETTINGS FILE", "Settings file", "", NATIVE_SHELL_ACTIONS ? "Open folder" : "");
  list.back().hint_is_path = true;
  action(SettingId::AboutExport, "SETTINGS FILE", "Export as options file" "…", NATIVE_SHELL_ACTIONS ? "One option per line, for --options-file" : "Writes video-compare.opt in the current folder", "Export" "…");
  action(SettingId::AboutResetAll, "RESET", "Reset all settings", "Erases every saved setting and restores the defaults", "Reset all");
  return list;
}

const char* TAB_TITLES[SETTINGS_TAB_COUNT] = {"Display", "Tone & color", "Playback & seek", "Performance", "Windows integration", "About"};

}  // namespace

bool is_session_setting(SettingId id) {
  return id == SettingId::LoopNow;
}

bool is_runtime_persisted_setting(SettingId id) {
  switch (id) {
    case SettingId::DisplayMode:
    case SettingId::TextureFiltering:
    case SettingId::InputAlignment:
    case SettingId::ToneMode:
    case SettingId::ToneLook:
    case SettingId::Dither:
    case SettingId::TenBpc:
    case SettingId::SeekMode:
    case SettingId::SeekAccuracy:
      return true;
    default:
      break;
  }
  return false;
}

bool is_action_setting(SettingId id) {
  return id == SettingId::AboutCopyVersion || id == SettingId::AboutUpdateCheck || id == SettingId::AboutUpdateInstall || id == SettingId::AboutSettingsFolder || id == SettingId::AboutExport || id == SettingId::AboutResetAll || id == SettingId::ExplorerRegister ||
         id == SettingId::ExplorerUnregister;
}

bool is_explorer_list_setting(SettingId id) {
  return id == SettingId::ExplorerEntryCompare || id == SettingId::ExplorerEntryLeftRef || id == SettingId::ExplorerEntryCompareWith || (id >= SettingId::ExplorerExtMkv && id <= SettingId::ExplorerExtY4m);
}

bool is_launch_only_setting(SettingId id) {
  return id == SettingId::WindowSizeAtStart || id == SettingId::StartFullscreen || id == SettingId::HighDpi;
}

bool is_restart_setting(SettingId id) {
  const SettingDescriptor* d = find_setting_descriptor(id);
  return d != nullptr && !d->live && !d->no_badge && !d->session && d->kind != SettingKind::Button && !d->key.empty();
}

std::set<SettingId> pending_restart_settings(const std::map<SettingId, std::string>& shown, const std::map<SettingId, std::string>& session) {
  std::set<SettingId> pending;
  for (const auto& entry : session) {
    if (!is_restart_setting(entry.first)) {
      continue;
    }
    const auto it = shown.find(entry.first);
    if (it != shown.end() && it->second != entry.second) {
      pending.insert(entry.first);
    }
  }
  return pending;
}

bool restart_now_available(const SettingsSnapshot& snapshot) {
  for (const SettingId id : snapshot.pending) {
    if (!is_launch_only_setting(id)) {
      return true;
    }
  }
  return false;
}

const std::vector<SettingDescriptor>& settings_descriptors() {
  static const std::vector<SettingDescriptor> descriptors = build_descriptors();
  return descriptors;
}

const SettingDescriptor* find_setting_descriptor(SettingId id) {
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (d.id == id) {
      return &d;
    }
  }
  return nullptr;
}

const char* settings_tab_title(SettingsTab tab) {
  return TAB_TITLES[static_cast<int>(tab)];
}

std::string format_stepper_value(const SettingDescriptor& descriptor, double value) {
  const double scale = std::pow(10.0, descriptor.decimals);
  double rounded = std::round(value * scale) / scale;
  if (rounded == 0.0) {
    rounded = 0.0;  // no "-0.0"
  }
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.*f", descriptor.decimals, rounded);
  return buffer;
}

std::string SettingsSnapshot::get(SettingId id) const {
  const auto it = values.find(id);
  return it == values.end() ? std::string() : it->second;
}

void set_explorer_registration_snapshot(SettingsSnapshot* snapshot, const std::string& state, const std::string& other_path) {
  const std::string rights = "For the current user, no administrator rights needed.";
  if (state == "registered") {
    snapshot->set_label(SettingId::ExplorerRegister, "Registered");
    snapshot->set_status(SettingId::ExplorerRegister, "ok");
    snapshot->set_button(SettingId::ExplorerRegister, "Re-register");
    snapshot->set_button(SettingId::ExplorerUnregister, "Unregister");
    snapshot->set_hint(SettingId::ExplorerRegister, rights + "\nRe-register after moving video-compare.exe or changing the options below.");
  } else if (state == "other") {
    snapshot->set_label(SettingId::ExplorerRegister, "Registered for another copy");
    snapshot->set_status(SettingId::ExplorerRegister, "warn");
    snapshot->set_button(SettingId::ExplorerRegister, "Re-register");
    snapshot->set_button(SettingId::ExplorerUnregister, "Unregister");
    snapshot->set_hint(SettingId::ExplorerRegister, "Points to " + other_path + "\nRe-register to use this copy.");
  } else {
    snapshot->set_label(SettingId::ExplorerRegister, "Not registered");
    snapshot->set_status(SettingId::ExplorerRegister, "off");
    snapshot->set_button(SettingId::ExplorerRegister, "Register");
    snapshot->set_button(SettingId::ExplorerUnregister, "");
    snapshot->set_hint(SettingId::ExplorerRegister, rights + "\nRegister adds Video-compare to the right-click menu of videos.");
  }
}

namespace {
// "software" for no hardware decoder; the name of the decoder otherwise.
std::string hw_decoder_display_name(const std::string& value) {
  std::string name = value;
  while (!name.empty() && name.back() == ' ') {
    name.pop_back();
  }
  std::string lower = name;
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return lower.empty() || lower == "none" ? std::string("software") : name;
}
}  // namespace

std::string hw_decoder_in_use_text(const std::string& left, const std::string& right) {
  const std::string l = hw_decoder_display_name(left);
  const std::string r = hw_decoder_display_name(right);
  if (l == r) {
    return "In use now: " + l + " on both sides";
  }
  return "In use now: left " + l + ", right " + r;
}

void set_hw_decoder_snapshot(SettingsSnapshot* snapshot, const std::string& left, const std::string& right) {
  if (left == "N/A" || right == "N/A") {
    return;
  }
  const std::string l = hw_decoder_display_name(left);
  const std::string r = hw_decoder_display_name(right);
  snapshot->set_label(SettingId::HwDecoderInUse, hw_decoder_in_use_text(left, right));
  // Green when both sides use the GPU, amber when only one does, grey for software on both.
  const bool left_hw = l != "software";
  const bool right_hw = r != "software";
  snapshot->set_status(SettingId::HwDecoderInUse, left_hw && right_hw ? "ok" : (left_hw || right_hw ? "warn" : "off"));
}

void draw_gear_icon(SDL_Renderer* renderer, int cx, int cy, int radius, SDL_Color color) {
  radius = std::max(radius, 4);
  const double thickness = std::max(2.0, radius / 3.5);
  const double ring_outer = std::max(2.5, radius * 0.62);
  const double ring_inner = std::max(1.0, ring_outer - thickness);
  const double pi = 3.14159265358979323846;
  SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);

  // A ring plus eight teeth (short spokes), filled pixel by pixel.
  std::vector<SDL_Point> points;
  points.reserve(static_cast<size_t>((2 * radius + 1) * (2 * radius + 1)) / 2);
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const double r = std::sqrt(static_cast<double>(dx * dx + dy * dy));
      bool on = r <= ring_outer + 0.25 && r >= ring_inner - 0.25;
      if (!on && r > ring_outer - 1.0 && r <= radius + 0.25) {
        const double angle = std::atan2(static_cast<double>(dy), static_cast<double>(dx));
        const double nearest = std::round(angle / (pi / 4.0)) * (pi / 4.0);
        on = r * std::abs(std::sin(angle - nearest)) <= thickness / 2.0;
      }
      if (on) {
        points.push_back(SDL_Point{cx + dx, cy + dy});
      }
    }
  }
  if (!points.empty()) {
    SDL_RenderDrawPoints(renderer, points.data(), static_cast<int>(points.size()));
  }
}

SettingsDialog::SettingsDialog(SDL_Renderer* renderer, const FontSelection& font_selection) : renderer_{renderer}, font_selection_{font_selection} {
  for (TTF_Font*& f : fonts_) {
    f = nullptr;
  }
}

SettingsDialog::~SettingsDialog() {
  release_textures();
  for (TTF_Font*& f : fonts_) {
    if (f != nullptr) {
      TTF_CloseFont(f);
      f = nullptr;
    }
  }
}

void SettingsDialog::open() {
  open_ = true;
  popover_open_ = false;
  scroll_ = 0;
  reset_all_armed_ = false;
}

void SettingsDialog::close() {
  open_ = false;
  reset_all_armed_ = false;
}

void SettingsDialog::set_scale(float scale) {
  scale_ = std::max(1.0F, scale);
}

void SettingsDialog::set_font_selection(const FontSelection& font_selection) {
  font_selection_ = font_selection;
  font_scale_built_ = 0.0F;  // rebuild_fonts() reopens every font at the next layout
  clear_text_cache();
}

void SettingsDialog::select_tab(SettingsTab tab) {
  if (tab != tab_) {
    tab_ = tab;
    scroll_ = 0;
  }
  reset_all_armed_ = false;
}

std::vector<SettingChange> SettingsDialog::take_changes() {
  std::vector<SettingChange> result;
  result.swap(changes_);
  return result;
}

void SettingsDialog::release_textures() {
  clear_text_cache();
  for (SDL_Texture*& texture : icon_textures_) {
    if (texture != nullptr) {
      SDL_DestroyTexture(texture);
      texture = nullptr;
    }
  }
}

void SettingsDialog::clear_text_cache() {
  for (auto& entry : text_cache_) {
    if (entry.second.texture != nullptr) {
      SDL_DestroyTexture(entry.second.texture);
    }
  }
  text_cache_.clear();
}

int SettingsDialog::px(double logical) const {
  return static_cast<int>(std::lround(logical * layout_.scale));
}

void SettingsDialog::rebuild_fonts(float scale) {
  if (std::abs(scale - font_scale_built_) < 0.001F && fonts_[0] != nullptr) {
    return;
  }
  const double sizes[static_cast<size_t>(Role::Count)] = {16.0, 13.0, 12.0, 11.0, 10.0};
  const FontWeight weights[static_cast<size_t>(Role::Count)] = {FontWeight::SemiBold, FontWeight::SemiBold, FontWeight::Regular, FontWeight::Regular, FontWeight::SemiBold};
  TTF_Font* fresh[static_cast<size_t>(Role::Count)];
  for (size_t i = 0; i < static_cast<size_t>(Role::Count); ++i) {
    try {
      fresh[i] = open_interface_font_at_size(font_selection_, std::max(8, static_cast<int>(std::lround(sizes[i] * scale))), weights[i], "settings text");
    } catch (...) {
      for (size_t j = 0; j < i; ++j) {
        TTF_CloseFont(fresh[j]);
      }
      throw;
    }
  }
  clear_text_cache();
  for (size_t i = 0; i < static_cast<size_t>(Role::Count); ++i) {
    if (fonts_[i] != nullptr) {
      TTF_CloseFont(fonts_[i]);
    }
    fonts_[i] = fresh[i];
  }
  font_scale_built_ = scale;
}

std::string SettingsDialog::shown_text(Role role, const std::string& text) {
  // A custom font may lack the horizontal ellipsis: draw three dots then.
  static const std::string ELLIPSIS = "…";
  const size_t at = text.find(ELLIPSIS);
  if (at == std::string::npos || (font(role) != nullptr && TTF_GlyphIsProvided32(font(role), 0x2026) != 0)) {
    return text;
  }
  std::string result = text;
  result.replace(at, ELLIPSIS.size(), "...");
  return result;
}

int SettingsDialog::text_width(Role role, const std::string& text) {
  int w = 0;
  int h = 0;
  if (font(role) != nullptr && !text.empty()) {
    TTF_SizeUTF8(font(role), text.c_str(), &w, &h);
  }
  return w;
}

std::string SettingsDialog::fit_text(Role role, const std::string& text, int max_width) {
  if (max_width <= 0 || text_width(role, text) <= max_width) {
    return text;
  }
  std::string cut = text;
  while (!cut.empty()) {
    // drop one UTF-8 character
    size_t last = cut.size() - 1;
    while (last > 0 && (static_cast<unsigned char>(cut[last]) & 0xC0) == 0x80) {
      --last;
    }
    cut.erase(last);
    if (text_width(role, cut + "...") <= max_width) {
      return cut + "...";
    }
  }
  return "";
}

std::string SettingsDialog::fit_text_middle(Role role, const std::string& text, int max_width) {
  if (max_width <= 0 || text_width(role, text) <= max_width) {
    return text;
  }
  // Keep the start and the end (a path ends with the file name): drop whole characters from the middle.
  size_t head = text.size() / 2;
  size_t tail = text.size() - head;
  auto utf8_start = [&](size_t pos) {
    while (pos < text.size() && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
      ++pos;
    }
    return pos;
  };
  auto utf8_head_end = [&](size_t pos) {
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
      --pos;
    }
    return pos;
  };
  while (head > 0 || tail > 0) {
    if (head >= tail && head > 0) {
      --head;
    } else if (tail > 0) {
      --tail;
    }
    const size_t head_end = utf8_head_end(head);
    const size_t tail_start = utf8_start(text.size() - tail);
    const std::string candidate = text.substr(0, head_end) + "..." + text.substr(tail_start);
    if (text_width(role, candidate) <= max_width) {
      return candidate;
    }
  }
  return "...";
}

int SettingsDialog::draw_text(Role role, const std::string& raw_text, int x, int y, SDL_Color color, int max_width, bool middle) {
  const std::string text = middle ? fit_text_middle(role, raw_text, max_width) : fit_text(role, raw_text, max_width);
  if (text.empty() || font(role) == nullptr) {
    return 0;
  }
  char key[64];
  std::snprintf(key, sizeof(key), "%d|%02x%02x%02x|", static_cast<int>(role), color.r, color.g, color.b);
  const std::string cache_key = std::string(key) + text;
  auto it = text_cache_.find(cache_key);
  if (it == text_cache_.end()) {
    SDL_Surface* surface = TTF_RenderUTF8_Blended(font(role), text.c_str(), color);
    if (surface == nullptr) {
      return 0;
    }
    CachedText cached;
    cached.texture = SDL_CreateTextureFromSurface(renderer_, surface);
    cached.w = surface->w;
    cached.h = surface->h;
    SDL_FreeSurface(surface);
    if (cached.texture == nullptr) {
      return 0;
    }
    SDL_SetTextureBlendMode(cached.texture, SDL_BLENDMODE_BLEND);
    if (text_cache_.size() > 600) {
      clear_text_cache();
    }
    it = text_cache_.emplace(cache_key, cached).first;
  }
  const SDL_Rect dst{x, y, it->second.w, it->second.h};
  SDL_RenderCopy(renderer_, it->second.texture, nullptr, &dst);
  return it->second.w;
}

void SettingsDialog::draw_text_centered(Role role, const std::string& text, const SDL_Rect& rect, SDL_Color color) {
  if (font(role) == nullptr) {
    return;
  }
  const int w = text_width(role, text);
  const int h = TTF_FontHeight(font(role));
  draw_text(role, text, rect.x + (rect.w - w) / 2, rect.y + (rect.h - h) / 2, color, rect.w);
}

SDL_Texture* SettingsDialog::icon_texture(int index) {
  if (index < 0 || index > 3) {
    return nullptr;
  }
  if (icon_textures_[index] == nullptr) {
    SDL_Surface* surface = create_app_icon_surface(static_cast<AppIcon>(index));
    if (surface == nullptr) {
      return nullptr;
    }
    const char* previous_hint = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    const std::string saved_hint = previous_hint != nullptr ? previous_hint : "";
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    icon_textures_[index] = SDL_CreateTextureFromSurface(renderer_, surface);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, saved_hint.empty() ? "nearest" : saved_hint.c_str());
    SDL_FreeSurface(surface);
    if (icon_textures_[index] != nullptr) {
      SDL_SetTextureBlendMode(icon_textures_[index], SDL_BLENDMODE_BLEND);
    }
  }
  return icon_textures_[index];
}

void SettingsDialog::fill(const SDL_Rect& rect, SDL_Color color) {
  SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
  SDL_RenderFillRect(renderer_, &rect);
}

void SettingsDialog::outline(const SDL_Rect& rect, SDL_Color color) {
  SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
  SDL_RenderDrawRect(renderer_, &rect);
}

std::string SettingsDialog::current_value(const SettingDescriptor& descriptor) const {
  const auto it = snapshot_.values.find(descriptor.id);
  return it != snapshot_.values.end() ? it->second : descriptor.default_value;
}

// The number a stepper shows and steps from. A value that is not a number (the default "auto" of a stepper with an auto button, when the
// snapshot gives no effective value) counts as 1.
static double stepper_number(const SettingDescriptor& descriptor, const std::string& value) {
  char* parse_end = nullptr;
  const double number = std::strtod(value.c_str(), &parse_end);
  if (value.empty() || parse_end == value.c_str()) {
    return std::max(descriptor.min_value, std::min(descriptor.max_value, 1.0));
  }
  return number;
}

float SettingsDialog::effective_scale() {
  compute_layout();
  return layout_.scale;
}

SDL_Rect SettingsDialog::dialog_rect() {
  compute_layout();
  return layout_.dialog;
}

SDL_Rect SettingsDialog::content_rect() {
  compute_layout();
  return layout_.content;
}

SDL_Rect SettingsDialog::tab_rect(SettingsTab tab) {
  compute_layout();
  return layout_.tabs[static_cast<int>(tab)];
}

SDL_Rect SettingsDialog::close_cross_rect() {
  compute_layout();
  return layout_.close_cross;
}

SDL_Rect SettingsDialog::reset_button_rect() {
  compute_layout();
  return layout_.reset_button;
}

SDL_Rect SettingsDialog::close_button_rect() {
  compute_layout();
  return layout_.close_button;
}

SDL_Rect SettingsDialog::restart_button_rect() {
  compute_layout();
  return layout_.restart_button;
}

bool SettingsDialog::item_shows(const Item& item, const SettingId id) const {
  if (item.descriptor != nullptr && item.descriptor->id == id) {
    return true;
  }
  if (item.companion != nullptr && item.companion->id == id) {
    return true;
  }
  for (const SettingDescriptor* member : item.members) {
    if (member->id == id) {
      return true;
    }
  }
  return false;
}

bool SettingsDialog::badge_rect(SettingId id, SDL_Rect* rect) {
  compute_layout();
  for (const Item& item : layout_.items) {
    if (item.type != Item::Type::Row || !item_shows(item, id)) {
      continue;
    }
    if (item.badge.w <= 0 || item.badge.y < layout_.content.y || item.badge.y + item.badge.h > layout_.content.y + layout_.content.h) {
      return false;
    }
    if (rect != nullptr) {
      *rect = item.badge;
    }
    return true;
  }
  return false;
}

int SettingsDialog::max_scroll() {
  compute_layout();
  return std::max(0, layout_.content_height - layout_.content.h);
}

bool SettingsDialog::control_rect(SettingId id, int index, SDL_Rect* rect) {
  compute_layout();
  for (const Item& item : layout_.items) {
    if (item.type != Item::Type::Row || item.descriptor == nullptr) {
      continue;
    }
    int part_index = index;
    if (item.companion != nullptr && item.companion->id == id) {
      if (index != 0 || item.companion_part.y < layout_.content.y || item.companion_part.y + item.companion_part.h > layout_.content.y + layout_.content.h) {
        return false;
      }
      if (rect != nullptr) {
        *rect = item.companion_part;
      }
      return true;
    }
    if (!item.members.empty()) {
      // A row of joined toggle buttons: the setting names its button, index must be 0.
      int found = -1;
      for (size_t m = 0; m < item.members.size(); ++m) {
        if (item.members[m]->id == id) {
          found = static_cast<int>(m);
        }
      }
      if (found < 0) {
        continue;
      }
      if (index != 0) {
        return false;
      }
      part_index = found;
    } else if (item.descriptor->id != id) {
      continue;
    }
    if (item.has_auto_button && part_index == 3) {
      // The auto button of a stepper row.
      const SDL_Rect& r = item.companion_part;
      if (r.y < layout_.content.y || r.y + r.h > layout_.content.y + layout_.content.h) {
        return false;
      }
      if (rect != nullptr) {
        *rect = r;
      }
      return true;
    }
    if (part_index < 0 || part_index >= static_cast<int>(item.parts.size())) {
      return false;
    }
    const SDL_Rect part = item.parts[static_cast<size_t>(part_index)];
    if (part.w == 0) {
      return false;  // a hidden button
    }
    // visible part inside the content area
    if (part.y < layout_.content.y || part.y + part.h > layout_.content.y + layout_.content.h) {
      return false;
    }
    if (rect != nullptr) {
      *rect = part;
    }
    return true;
  }
  return false;
}

// Places the controls of one row (everything right of the label): the parts of the item, right-aligned to control_right. Sets
// *control_left to the left edge of the leftmost control.
void SettingsDialog::place_controls(Item& item, const SettingDescriptor& d, const bool grouped, const int row_mid, const int control_right, int* control_left_out) {
  const int control_h = px(28);
  int control_left = *control_left_out;
  switch (d.kind) {
    case SettingKind::Choice: {
      std::vector<int> widths;
      int total = 0;
      for (const std::string& label : item.choice_labels) {
        const int w = std::max(px(52), text_width(Role::Control, shown_text(Role::Control, label)) + px(24));
        widths.push_back(w);
        total += w;
      }
      total -= px(1) * static_cast<int>(item.choice_labels.size() > 0 ? item.choice_labels.size() - 1 : 0);
      int right_edge = control_right;
      if (item.companion != nullptr) {
        const int companion_w = std::max(px(52), text_width(Role::Control, item.companion->button_label) + px(24));
        item.companion_part = {control_right - companion_w, row_mid - control_h / 2, companion_w, control_h};
        right_edge = item.companion_part.x - px(10);
      }
      int x = right_edge - total;
      control_left = x;
      for (const int w : widths) {
        item.parts.push_back({x, row_mid - control_h / 2, w, control_h});
        x += w - px(1);
      }
      break;
    }
    case SettingKind::IconChoice: {
      const int box = px(36);
      const int gap = px(6);
      const int total = static_cast<int>(d.choices.size()) * box + static_cast<int>(d.choices.size() - 1) * gap;
      int x = control_right - total;
      control_left = x;
      for (size_t i = 0; i < d.choices.size(); ++i) {
        item.parts.push_back({x, row_mid - box / 2, box, box});
        x += box + gap;
      }
      break;
    }
    case SettingKind::Toggle: {
      if (grouped) {
        std::vector<int> widths;
        int total = 0;
        for (const SettingDescriptor* member : item.members) {
          const int w = std::max(px(52), text_width(Role::Control, member->button_label) + px(24));
          widths.push_back(w);
          total += w;
        }
        total -= px(1) * static_cast<int>(item.members.size() - 1);
        int x = control_right - total;
        control_left = x;
        for (const int w : widths) {
          item.parts.push_back({x, row_mid - control_h / 2, w, control_h});
          x += w - px(1);
        }
      } else {
        const int w = px(38);
        const int h = px(22);
        item.parts.push_back({control_right - w, row_mid - h / 2, w, h});
        control_left = control_right - w;
      }
      break;
    }
    case SettingKind::Stepper: {
      const int button = px(28);
      const int value_w = std::max(text_width(Role::Control, format_stepper_value(d, d.min_value) + d.unit), text_width(Role::Control, format_stepper_value(d, d.max_value) + d.unit)) + px(20);
      int stepper_right = control_right;
      if (!d.auto_button.empty()) {
        // An extra button after the stepper (UI scale: Auto); the companion part is its rectangle.
        const int auto_w = std::max(px(52), text_width(Role::Control, d.auto_button) + px(24));
        item.has_auto_button = true;
        item.companion_part = {control_right - auto_w, row_mid - control_h / 2, auto_w, control_h};
        stepper_right = item.companion_part.x - px(10);
      }
      const int plus_x = stepper_right - button;
      const int value_x = plus_x - value_w + px(1);
      const int minus_x = value_x - button + px(1);
      item.parts.push_back({minus_x, row_mid - control_h / 2, button, control_h});
      item.parts.push_back({value_x, row_mid - control_h / 2, value_w, control_h});
      item.parts.push_back({plus_x, row_mid - control_h / 2, button, control_h});
      control_left = minus_x;
      break;
    }
    case SettingKind::Button: {
      if (grouped) {
        // Separate buttons of one row (Register, Unregister), right-aligned; a button with no text is hidden (an empty part).
        std::vector<int> widths;
        int total = 0;
        for (const SettingDescriptor* member : item.members) {
          const std::string text = button_text(*member);
          const int w = text.empty() ? 0 : text_width(Role::Control, shown_text(Role::Control, text)) + px(28);
          widths.push_back(w);
          total += w > 0 ? w + px(10) : 0;
        }
        int x = control_right - std::max(0, total - px(10));
        control_left = x;
        for (const int w : widths) {
          item.parts.push_back(w > 0 ? SDL_Rect{x, row_mid - control_h / 2, w, control_h} : SDL_Rect{0, 0, 0, 0});
          x += w > 0 ? w + px(10) : 0;
        }
        break;
      }
      if (!button_text(d).empty()) {
        // The Reset all button grows to hold its confirming text.
        int w = text_width(Role::Control, shown_text(Role::Control, button_text(d)));
        if (d.id == SettingId::AboutResetAll) {
          w = std::max(w, text_width(Role::Control, "Click again to confirm"));
        }
        w += px(28);
        item.parts.push_back({control_right - w, row_mid - control_h / 2, w, control_h});
        control_left = control_right - w;
      }
      break;
    }
  }
  *control_left_out = control_left;
}

void SettingsDialog::compute_layout() {
  if (popover_open_) {
    compute_popover_layout();
    return;
  }
  int window_w = 0;
  int window_h = 0;
  SDL_GetRendererOutputSize(renderer_, &window_w, &window_h);
  window_w = std::max(window_w, 1);
  window_h = std::max(window_h, 1);

  const float fit = std::min(static_cast<float>(window_w - 2 * SCREEN_MARGIN) / static_cast<float>(DIALOG_W), static_cast<float>(window_h - 2 * SCREEN_MARGIN) / static_cast<float>(DIALOG_H));
  const float scale = std::max(0.5F, std::min(scale_, fit));
  rebuild_fonts(scale);

  Layout& L = layout_;
  L.window_w = window_w;
  L.window_h = window_h;
  L.scale = scale;

  const int dialog_w = std::max(120, std::min(px(DIALOG_W), window_w - 2 * SCREEN_MARGIN));
  const int dialog_h = std::max(120, std::min(px(DIALOG_H), window_h - 2 * SCREEN_MARGIN));
  L.dialog = {(window_w - dialog_w) / 2, (window_h - dialog_h) / 2, dialog_w, dialog_h};
  L.header = {L.dialog.x, L.dialog.y, dialog_w, px(HEADER_H)};
  const int cross = px(28);
  L.close_cross = {L.dialog.x + dialog_w - px(14) - cross, L.dialog.y + (px(HEADER_H) - cross) / 2, cross, cross};
  L.footer = {L.dialog.x, L.dialog.y + dialog_h - px(FOOTER_H), dialog_w, px(FOOTER_H)};
  L.tab_column = {L.dialog.x, L.dialog.y + px(HEADER_H), px(TAB_COLUMN_W), dialog_h - px(HEADER_H) - px(FOOTER_H)};
  for (int i = 0; i < SETTINGS_TAB_COUNT; ++i) {
    L.tabs[i] = {L.tab_column.x, L.tab_column.y + px(8) + i * px(36), L.tab_column.w, px(36)};
  }
  L.content = {L.tab_column.x + L.tab_column.w, L.tab_column.y, dialog_w - L.tab_column.w, L.tab_column.h};

  // Footer: the buttons on the right; "Restart now" left of them while a change waits for a restart.
  const int badge_h = px(20);
  const int footer_mid = L.footer.y + L.footer.h / 2;
  const int button_h = px(28);
  const int close_w = text_width(Role::Control, "Close (Esc)") + px(28);
  const int reset_w = text_width(Role::Control, "Reset this tab") + px(28);
  L.close_button = {L.dialog.x + dialog_w - px(20) - close_w, footer_mid - button_h / 2, close_w, button_h};
  L.reset_button = {L.close_button.x - px(10) - reset_w, footer_mid - button_h / 2, reset_w, button_h};
  L.restart_button = {0, 0, 0, 0};
  if (restart_now_available(snapshot_)) {
    const int restart_w = text_width(Role::Control, "Restart now") + px(28);
    L.restart_button = {L.reset_button.x - px(10) - restart_w, footer_mid - button_h / 2, restart_w, button_h};
  }

  // Content items, first with y relative to the top of the scrolled content.
  L.items.clear();
  const int x0 = L.content.x + px(24);
  const int x1 = L.content.x + L.content.w - px(24);
  int y = px(8);
  std::string last_section;
  auto add_section = [&](const std::string& title) {
    Item item;
    item.type = Item::Type::Section;
    item.text = title;
    item.rect = {x0, y, x1 - x0, px(SECTION_H)};
    y += px(SECTION_H);
    L.items.push_back(item);
  };
  auto add_note = [&](const std::string& text) {
    Item item;
    item.type = Item::Type::Note;
    item.text = text;
    item.rect = {x0, y, x1 - x0, px(NOTE_H)};
    y += px(NOTE_H);
    L.items.push_back(item);
  };

  const std::vector<SettingDescriptor>& all = settings_descriptors();
  int preview_top = 0;
  for (size_t index = 0; index < all.size(); ++index) {
    const SettingDescriptor& d = all[index];
    if (d.tab != tab_ || d.session) {
      continue;
    }
    if (d.tab == SettingsTab::Windows && !NATIVE_SHELL_ACTIONS) {
      continue;  // the Explorer menu exists on Windows only; a note replaces the rows below
    }
    if (d.joins_previous_row) {
      continue;  // drawn at the end of the row before it
    }
    if (d.section != last_section) {
      add_section(d.section);
      last_section = d.section;
    }
    Item item;
    item.type = Item::Type::Row;
    item.descriptor = &d;

    // A group of toggles (or of buttons) is one row of joined buttons, led by its first member.
    const bool grouped = (d.kind == SettingKind::Toggle || d.kind == SettingKind::Button) && !d.group.empty();
    if (grouped) {
      item.members.push_back(&d);
      while (index + 1 < all.size() && all[index + 1].tab == d.tab && all[index + 1].kind == d.kind && all[index + 1].group == d.group) {
        ++index;
        item.members.push_back(&all[index]);
      }
    }

    // A Choice row may end with the toggle button of the descriptor that follows it (Window at start + Fullscreen).
    if (d.kind == SettingKind::Choice && index + 1 < all.size() && all[index + 1].tab == d.tab && all[index + 1].joins_previous_row) {
      ++index;
      item.companion = &all[index];
    }

    // Label, hint lines and disabled state (the snapshot may replace the texts).
    const auto label_override = snapshot_.labels.find(d.id);
    item.label = label_override != snapshot_.labels.end() ? label_override->second : (grouped ? d.group_label : d.label);
    const auto disabled_it = snapshot_.disabled.find(d.id);
    item.disabled = disabled_it != snapshot_.disabled.end();
    const auto hint_override = snapshot_.hints.find(d.id);
    std::string hint = item.disabled ? disabled_it->second : (hint_override != snapshot_.hints.end() ? hint_override->second : (grouped ? d.group_hint : d.hint));
    {
      size_t start = 0;
      while (true) {
        const size_t end = hint.find('\n', start);
        item.hint_lines.push_back(hint.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
          break;
        }
        start = end + 1;
      }
    }
    const int extra_lines = static_cast<int>(item.hint_lines.size()) - 1;
    const int hint_h = font(Role::Hint) != nullptr ? TTF_FontHeight(font(Role::Hint)) : px(14);
    item.rect = {x0, y, x1 - x0, px(ROW_H) + std::max(0, extra_lines) * (hint_h + px(1))};
    y += item.rect.h;

    const int row_mid = item.rect.y + item.rect.h / 2;
    const int control_right = x1;
    int control_left = control_right;

    item.choice_labels = d.choices;
    place_controls(item, d, grouped, row_mid, control_right, &control_left);
    if (d.control_column != 0) {
      // The control sits next to its label (a fixed column, or right after the text) instead of at the right edge.
      int target = x0 + px(WINDOWS_CONTROL_COLUMN);
      if (d.control_column > 0) {
        target = x0 + px(d.control_column);
      } else {
        int text_w = text_width(Role::Label, shown_text(Role::Label, item.label));
        for (const std::string& line : item.hint_lines) {
          text_w = std::max(text_w, text_width(Role::Hint, line));
        }
        target = std::max(target, x0 + (d.id == SettingId::ExplorerRegister ? px(18) : 0) + text_w + px(24));
      }
      target = std::max(x0 + px(40), std::min(target, control_left));
      const int shift = target - control_left;
      for (SDL_Rect& part : item.parts) {
        part.x += part.w > 0 ? shift : 0;
      }
      item.companion_part.x += item.companion_part.w > 0 ? shift : 0;
      control_left = target;
    }
    item.label_area = {x0, item.rect.y, std::max(px(40), control_left - px(16) - x0), item.rect.h};
    if (d.label_max_width > 0) {
      item.label_area.w = std::min(item.label_area.w, px(d.label_max_width));
    }
    if (d.id == SettingId::ExplorerRegister || d.id == SettingId::AboutUpdateCheck || d.id == SettingId::HwDecoderInUse) {
      // The status dot sits before the label.
      const int dot = px(10);
      item.dot = {x0, 0, dot, dot};  // the vertical position is the label's, known when drawing
      item.label_area.x += dot + px(8);
      item.label_area.w = std::max(px(40), item.label_area.w - dot - px(8));
    }
    {
      // The pending badge: right after the label, on its line, only while the row holds a change that waits for a restart.
      bool pending = false;
      bool next_launch_only = true;
      for (const SettingId id : snapshot_.pending) {
        if (item_shows(item, id)) {
          pending = true;
          next_launch_only = next_launch_only && is_launch_only_setting(id);
        }
      }
      if (pending) {
        item.badge_next_launch = next_launch_only;
        const int badge_w = text_width(Role::Tiny, next_launch_only ? "Next launch" : "Restart") + px(16);
        const int gap = px(10);
        const int label_w = std::min(text_width(Role::Label, shown_text(Role::Label, item.label)), std::max(0, item.label_area.w - badge_w - gap));
        const int label_h = font(Role::Label) != nullptr ? TTF_FontHeight(font(Role::Label)) : px(16);
        const int lines = static_cast<int>(item.hint_lines.size());
        const int text_block = label_h + (lines > 0 ? px(3) + lines * hint_h + (lines - 1) * px(1) : 0);
        const int text_y = item.rect.y + (item.rect.h - text_block) / 2;
        item.badge = {item.label_area.x + label_w + gap, text_y + (label_h - badge_h) / 2, badge_w, badge_h};
      }
    }
    L.items.push_back(item);

    // A small picture of the resulting menu sits to the right of the three entry rows, between their labels and their switches.
    if (d.id == SettingId::ExplorerEntryCompare) {
      preview_top = item.rect.y;
    }
    if (d.id == SettingId::ExplorerEntryCompareWith) {
      Item preview;
      preview.type = Item::Type::Preview;
      const int left = (item.parts.empty() ? x0 + px(WINDOWS_CONTROL_COLUMN) : item.parts[0].x + item.parts[0].w) + px(PREVIEW_GAP);
      preview.rect = {left, preview_top + px(6), x1 - left, item.rect.y + item.rect.h - preview_top - px(12)};
      if (preview.rect.w >= px(PREVIEW_MIN_W)) {  // a very small dialog hides the picture
        L.items.push_back(preview);
      }
    }
  }

  if (tab_ == SettingsTab::Windows && !NATIVE_SHELL_ACTIONS) {
    add_section("EXPLORER MENU");
    add_note("Only available on Windows");
  }
  y += px(10);
  L.content_height = y;

  clamp_scroll();
  const int dy = L.content.y - scroll_;
  for (Item& item : L.items) {
    item.rect.y += dy;
    item.label_area.y += dy;
    item.badge.y += dy;
    for (SDL_Rect& part : item.parts) {
      part.y += dy;
    }
    item.companion_part.y += dy;
  }
}

void SettingsDialog::clamp_scroll() {
  const int max_scroll = std::max(0, layout_.content_height - layout_.content.h);
  scroll_ = std::max(0, std::min(scroll_, max_scroll));
}

void SettingsDialog::scroll_by(int pixels) {
  compute_layout();
  scroll_ += pixels;
  clamp_scroll();
}

void SettingsDialog::draw_badge(const SDL_Rect& rect, bool next_launch) {
  fill(rect, RESTART_BG_COLOR);
  draw_text_centered(Role::Tiny, next_launch ? "Next launch" : "Restart", rect, RESTART_TEXT_COLOR);
}

void SettingsDialog::draw_item(const Item& item) {
  if (item.type == Item::Type::Section) {
    const int h = font(Role::Tiny) != nullptr ? TTF_FontHeight(font(Role::Tiny)) : px(10);
    draw_text(Role::Tiny, item.text, item.rect.x, item.rect.y + item.rect.h - h - px(5), HINT_COLOR, item.rect.w);
    return;
  }
  if (item.type == Item::Type::Note) {
    const int h = TTF_FontHeight(font(Role::Hint));
    draw_text(Role::Hint, item.text, item.rect.x, item.rect.y + (item.rect.h - h) / 2, DISABLED_TEXT_COLOR, item.rect.w);
    return;
  }
  if (item.type == Item::Type::Preview) {
    draw_explorer_preview(item.rect);
    return;
  }

  const SettingDescriptor& d = *item.descriptor;
  const std::string value = current_value(d);
  const bool disabled = item.disabled;

  // separator under the row
  fill({item.rect.x, item.rect.y + item.rect.h - 1, item.rect.w, 1}, SEPARATOR_COLOR);

  const int label_h = TTF_FontHeight(font(Role::Label));
  const int hint_h = TTF_FontHeight(font(Role::Hint));
  const int lines = static_cast<int>(item.hint_lines.size());
  const int text_block = label_h + (lines > 0 ? px(3) + lines * hint_h + (lines - 1) * px(1) : 0);
  const int text_y = item.rect.y + ((item.main_h > 0 ? item.main_h : item.rect.h) - text_block) / 2;
  // A popover row draws its keyboard shortcut after the label, so the label may use only the room left of it.
  const int shortcut_room = item.shortcut.empty() ? 0 : text_width(Role::Tiny, item.shortcut) + px(8) + px(14);
  const int badge_room = item.badge.w > 0 ? item.badge.w + px(10) : 0;
  const int label_drawn = draw_text(Role::Label, shown_text(Role::Label, item.label), item.label_area.x, text_y, disabled ? DISABLED_TEXT_COLOR : LABEL_COLOR, item.label_area.w - shortcut_room - badge_room);
  if (!item.shortcut.empty()) {
    draw_shortcut_chip(item, item.label_area.x + label_drawn + px(8), text_y + label_h / 2);
  }
  if (item.dot.w > 0) {
    // Status dot: green when registered for this copy, amber for another copy, grey otherwise.
    const auto status = snapshot_.status.find(d.id);
    const std::string state = status != snapshot_.status.end() ? status->second : std::string();
    const SDL_Color color = state == "ok" ? SDL_Color{108, 200, 130, 255} : (state == "warn" ? SDL_Color{240, 189, 102, 255} : SDL_Color{110, 119, 128, 255});
    const int radius = item.dot.w / 2;
    const int cx = item.dot.x + radius;
    const int cy = text_y + label_h / 2;
    SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, 255);
    for (int dy = -radius; dy <= radius; ++dy) {
      for (int dx = -radius; dx <= radius; ++dx) {
        if (dx * dx + dy * dy <= radius * radius + radius / 2) {
          SDL_RenderDrawPoint(renderer_, cx + dx, cy + dy);
        }
      }
    }
  }
  for (int i = 0; i < lines; ++i) {
    draw_text(Role::Hint, item.hint_lines[static_cast<size_t>(i)], item.label_area.x, text_y + label_h + px(3) + i * (hint_h + px(1)), disabled ? DISABLED_TEXT_COLOR : HINT_COLOR, item.label_area.w, d.hint_is_path);
  }

  for (size_t i = 0; i < item.note_lines.size(); ++i) {
    draw_text(Role::Hint, item.note_lines[i], item.label_area.x, item.rect.y + item.main_h + static_cast<int>(i) * (hint_h + px(1)), DISABLED_TEXT_COLOR, item.rect.w);
  }

  const SDL_Color idle_text = disabled ? DISABLED_TEXT_COLOR : CHOICE_TEXT_COLOR;
  switch (d.kind) {
    case SettingKind::Choice: {
      for (size_t i = 0; i < item.parts.size(); ++i) {
        const SDL_Rect& r = item.parts[i];
        const bool current = d.choice_values[i] == value;
        const bool hovered = !disabled && inside(r, mouse_x_, mouse_y_);
        if (disabled) {
          // Greyed, but the current choice stays readable.
          fill(r, current ? TAB_SELECTED_COLOR : CHOICE_BG_COLOR);
          outline(r, CHOICE_BORDER_COLOR);
          draw_text_centered(Role::Control, shown_text(Role::Control, item.choice_labels[i]), r, current ? HINT_COLOR : DISABLED_TEXT_COLOR);
          continue;
        }
        fill(r, current ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
        outline(r, current ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
        draw_text_centered(Role::Control, shown_text(Role::Control, item.choice_labels[i]), r, current ? AMBER_TEXT_COLOR : CHOICE_TEXT_COLOR);
      }
      if (item.companion != nullptr) {
        // The toggle button at the end of the row: amber when on, like a current choice.
        const SDL_Rect& r = item.companion_part;
        const bool on = current_value(*item.companion) == "on";
        const bool hovered = !disabled && inside(r, mouse_x_, mouse_y_);
        fill(r, on ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
        outline(r, on ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
        draw_text_centered(Role::Control, item.companion->button_label, r, on ? AMBER_TEXT_COLOR : CHOICE_TEXT_COLOR);
      }
      break;
    }
    case SettingKind::IconChoice: {
      for (size_t i = 0; i < item.parts.size(); ++i) {
        const SDL_Rect& r = item.parts[i];
        const bool current = d.choice_values[i] == value;
        const bool hovered = inside(r, mouse_x_, mouse_y_);
        fill(r, current ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
        outline(r, current ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
        if (current) {
          const SDL_Rect inner{r.x + 1, r.y + 1, r.w - 2, r.h - 2};
          outline(inner, CURRENT_BORDER_COLOR);
        }
        SDL_Texture* texture = icon_texture(static_cast<int>(i));
        if (texture != nullptr) {
          const int size = px(28);
          const SDL_Rect dst{r.x + (r.w - size) / 2, r.y + (r.h - size) / 2, size, size};
          SDL_RenderCopy(renderer_, texture, nullptr, &dst);
        }
      }
      break;
    }
    case SettingKind::Toggle: {
      if (!item.members.empty()) {
        // Joined buttons; each is on (amber, like the current choice of a Choice) or off.
        for (size_t i = 0; i < item.parts.size() && i < item.members.size(); ++i) {
          const SDL_Rect& r = item.parts[i];
          const auto member_value = snapshot_.values.find(item.members[i]->id);
          const bool on = (member_value != snapshot_.values.end() ? member_value->second : item.members[i]->default_value) == "on";
          const bool hovered = !disabled && inside(r, mouse_x_, mouse_y_);
          if (disabled) {
            fill(r, on ? TAB_SELECTED_COLOR : CHOICE_BG_COLOR);
            outline(r, CHOICE_BORDER_COLOR);
            draw_text_centered(Role::Control, item.members[i]->button_label, r, on ? HINT_COLOR : DISABLED_TEXT_COLOR);
            continue;
          }
          fill(r, on ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
          outline(r, on ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
          draw_text_centered(Role::Control, item.members[i]->button_label, r, on ? AMBER_TEXT_COLOR : CHOICE_TEXT_COLOR);
        }
        break;
      }
      const SDL_Rect& r = item.parts[0];
      const bool on = value == "on";
      fill(r, disabled ? (on ? SDL_Color{88, 74, 50, 255} : SDL_Color{44, 50, 57, 255}) : (on ? SWITCH_ON_COLOR : SWITCH_OFF_COLOR));
      const int pad = px(3);
      const int knob_w = r.h - 2 * pad;
      const SDL_Rect knob{on ? r.x + r.w - pad - knob_w : r.x + pad, r.y + pad, knob_w, knob_w};
      fill(knob, disabled ? SDL_Color{120, 128, 136, 255} : KNOB_COLOR);
      break;
    }
    case SettingKind::Stepper: {
      const double number = stepper_number(d, value);
      const bool at_min = number <= d.min_value + 1e-9;
      const bool at_max = number >= d.max_value - 1e-9;
      const SDL_Rect& minus = item.parts[0];
      const SDL_Rect& box = item.parts[1];
      const SDL_Rect& plus = item.parts[2];
      fill(minus, !at_min && inside(minus, mouse_x_, mouse_y_) ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
      outline(minus, CHOICE_BORDER_COLOR);
      draw_text_centered(Role::Label, "-", minus, at_min ? DISABLED_TEXT_COLOR : CHOICE_TEXT_COLOR);
      fill(box, FOOTER_COLOR);
      outline(box, CHOICE_BORDER_COLOR);
      draw_text_centered(Role::Control, format_stepper_value(d, number) + d.unit, box, LABEL_COLOR);
      fill(plus, !at_max && inside(plus, mouse_x_, mouse_y_) ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
      outline(plus, CHOICE_BORDER_COLOR);
      draw_text_centered(Role::Label, "+", plus, at_max ? DISABLED_TEXT_COLOR : CHOICE_TEXT_COLOR);
      if (item.has_auto_button) {
        // Amber while the value is automatic, like a current choice.
        const SDL_Rect& r = item.companion_part;
        const bool automatic = snapshot_.is_automatic(d.id);
        const bool hovered = !disabled && inside(r, mouse_x_, mouse_y_);
        fill(r, automatic ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
        outline(r, automatic ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
        draw_text_centered(Role::Control, d.auto_button, r, automatic ? AMBER_TEXT_COLOR : CHOICE_TEXT_COLOR);
      }
      break;
    }
    case SettingKind::Button: {
      if (!item.members.empty()) {
        for (size_t i = 0; i < item.parts.size() && i < item.members.size(); ++i) {
          const SDL_Rect& r = item.parts[i];
          if (r.w == 0) {
            continue;  // hidden button
          }
          const bool hovered = inside(r, mouse_x_, mouse_y_);
          fill(r, hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
          outline(r, CHOICE_BORDER_COLOR);
          draw_text_centered(Role::Control, shown_text(Role::Control, button_text(*item.members[i])), r, idle_text);
        }
        break;
      }
      if (item.parts.empty()) {
        break;
      }
      const SDL_Rect& r = item.parts[0];
      const bool armed = d.id == SettingId::AboutResetAll && reset_all_armed_;
      const bool hovered = inside(r, mouse_x_, mouse_y_);
      fill(r, armed ? CURRENT_BG_COLOR : (hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR));
      outline(r, armed ? CURRENT_BORDER_COLOR : CHOICE_BORDER_COLOR);
      draw_text_centered(Role::Control, armed ? "Click again to confirm" : shown_text(Role::Control, button_text(d)), r, armed ? AMBER_TEXT_COLOR : idle_text);
      break;
    }
  }
  if (item.badge.w > 0) {
    draw_badge(item.badge, item.badge_next_launch);
  }
}

std::string SettingsDialog::button_text(const SettingDescriptor& descriptor) const {
  if (popover_open_ && descriptor.id == SettingId::ExplorerRegister && snapshot_.status.count(descriptor.id) != 0 && snapshot_.status.at(descriptor.id) == "ok") {
    return std::string();  // the popover offers only Unregister for a copy that is registered (Re-register is in the Windows integration tab)
  }
  const auto it = snapshot_.buttons.find(descriptor.id);
  return it != snapshot_.buttons.end() ? it->second : descriptor.button_label;
}

// A small picture of the right-click menu the current choices register: a submenu next to a "Video-compare" item, or the entries
// directly in the menu. It only reads the snapshot (placement and the three entry switches).
void SettingsDialog::draw_explorer_preview(const SDL_Rect& rect) {
  fill(rect, FOOTER_COLOR);
  outline(rect, SEPARATOR_COLOR);
  if (font(Role::Hint) == nullptr) {
    return;
  }
  const auto on = [&](SettingId id) {
    const auto it = snapshot_.values.find(id);
    const SettingDescriptor* d = find_setting_descriptor(id);
    return (it != snapshot_.values.end() ? it->second : (d != nullptr ? d->default_value : std::string())) == "on";
  };
  const auto placement = snapshot_.values.find(SettingId::ExplorerPlacement);
  const bool top_level = placement != snapshot_.values.end() && placement->second == "top";
  std::vector<std::string> entries;
  if (on(SettingId::ExplorerEntryCompare)) {
    entries.push_back("Compare selected videos");
  }
  if (on(SettingId::ExplorerEntryLeftRef)) {
    entries.push_back("Set as left reference");
    entries.push_back("Compare with left reference");
  }
  if (on(SettingId::ExplorerEntryCompareWith)) {
    entries.push_back("Compare with" "…");
  }
  if (entries.empty()) {
    entries.push_back("(no entries)");
  }

  const int row_h = px(17);
  const int pad = px(5);
  const int text_h = TTF_FontHeight(font(Role::Hint));
  const auto draw_box = [&](int x, int y, int w, const std::vector<std::string>& rows, int highlighted, bool chevron, bool dim_all_but_entries, int first_entry, int entry_count) {
    const SDL_Rect box{x, y, w, static_cast<int>(rows.size()) * row_h + 2 * px(3)};
    fill(box, PANEL_COLOR);
    outline(box, CHOICE_BORDER_COLOR);
    for (size_t i = 0; i < rows.size(); ++i) {
      const SDL_Rect row{box.x + 1, box.y + px(3) + static_cast<int>(i) * row_h, box.w - 2, row_h};
      const bool is_highlighted = static_cast<int>(i) == highlighted;
      if (is_highlighted) {
        fill(row, TAB_SELECTED_COLOR);
        fill({row.x, row.y, px(2), row.h}, CURRENT_BORDER_COLOR);
      }
      const bool is_entry = static_cast<int>(i) >= first_entry && static_cast<int>(i) < first_entry + entry_count;
      const SDL_Color color = is_highlighted ? AMBER_TEXT_COLOR : ((dim_all_but_entries && !is_entry) ? DISABLED_TEXT_COLOR : LABEL_COLOR);
      draw_text(Role::Hint, rows[i], row.x + pad + px(2), row.y + (row.h - text_h) / 2, color, row.w - 2 * pad - (is_highlighted && chevron ? px(12) : 0));
      if (is_highlighted && chevron) {
        draw_text(Role::Hint, ">", row.x + row.w - pad - px(8), row.y + (row.h - text_h) / 2, color);
      }
    }
    return box;
  };

  const int x = rect.x + px(10);
  const int y = rect.y + px(8);
  if (top_level) {
    std::vector<std::string> rows = {"Open"};
    rows.insert(rows.end(), entries.begin(), entries.end());
    rows.push_back("Properties");
    draw_box(x, y, std::min(rect.w - px(20), px(190)), rows, 1, false, true, 1, static_cast<int>(entries.size()));
  } else {
    const int left_w = px(116);
    const SDL_Rect left = draw_box(x, y, left_w, {"Open", "Video-compare", "Properties"}, 1, true, true, 1, 1);
    const int sub_x = left.x + left.w - px(2);
    draw_box(sub_x, y + row_h, std::min(rect.x + rect.w - px(10) - sub_x, px(196)), entries, -1, false, false, 0, 0);
  }
  draw_text(Role::Tiny, "Preview of the right-click menu", rect.x + px(10), rect.y + rect.h - TTF_FontHeight(font(Role::Tiny)) - px(4), HINT_COLOR, rect.w - px(20));
}

void SettingsDialog::render(const SettingsSnapshot& snapshot) {
  snapshot_ = snapshot;
  if (popover_open_ && renderer_ != nullptr) {
    render_popover();
    return;
  }
  if (!open_ || renderer_ == nullptr) {
    return;
  }
  compute_layout();
  const Layout& L = layout_;

  SDL_BlendMode previous_blend = SDL_BLENDMODE_NONE;
  SDL_GetRenderDrawBlendMode(renderer_, &previous_blend);
  const SDL_bool had_clip = SDL_RenderIsClipEnabled(renderer_);
  SDL_Rect previous_clip{0, 0, 0, 0};
  if (had_clip == SDL_TRUE) {
    SDL_RenderGetClipRect(renderer_, &previous_clip);
  }
  SDL_RenderSetClipRect(renderer_, nullptr);
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

  fill({0, 0, L.window_w, L.window_h}, OVERLAY_COLOR);

  // panel
  fill(L.dialog, PANEL_COLOR);

  // header
  fill(L.header, HEADER_COLOR);
  fill({L.header.x, L.header.y + L.header.h - 1, L.header.w, 1}, PANEL_BORDER_COLOR);
  {
    const int h = TTF_FontHeight(font(Role::Title));
    draw_text(Role::Title, "Settings", L.header.x + px(20), L.header.y + (L.header.h - h) / 2, LABEL_COLOR, L.header.w - px(80));
    const bool hovered = inside(L.close_cross, mouse_x_, mouse_y_);
    if (hovered) {
      fill(L.close_cross, PANEL_BORDER_COLOR);
    }
    const int inset = px(9);
    const SDL_Rect c = L.close_cross;
    SDL_SetRenderDrawColor(renderer_, LABEL_COLOR.r, LABEL_COLOR.g, LABEL_COLOR.b, 255);
    for (int k = 0; k < std::max(2, px(1.5)); ++k) {
      SDL_RenderDrawLine(renderer_, c.x + inset + k, c.y + inset, c.x + c.w - inset - 1 + k, c.y + c.h - inset - 1);
      SDL_RenderDrawLine(renderer_, c.x + c.w - inset - 1 + k, c.y + inset, c.x + inset + k, c.y + c.h - inset - 1);
    }
  }

  // tab column
  fill(L.tab_column, TAB_COLUMN_COLOR);
  fill({L.tab_column.x + L.tab_column.w - 1, L.tab_column.y, 1, L.tab_column.h}, SEPARATOR_COLOR);
  for (int i = 0; i < SETTINGS_TAB_COUNT; ++i) {
    const SDL_Rect& r = L.tabs[i];
    const bool selected = static_cast<int>(tab_) == i;
    if (selected) {
      fill(r, TAB_SELECTED_COLOR);
      fill({r.x, r.y, px(3), r.h}, CURRENT_BORDER_COLOR);
    } else if (inside(r, mouse_x_, mouse_y_)) {
      fill(r, TAB_HOVER_COLOR);
    }
    const int h = TTF_FontHeight(font(Role::Label));
    draw_text(Role::Label, TAB_TITLES[i], r.x + px(14), r.y + (r.h - h) / 2, selected ? AMBER_TEXT_COLOR : TAB_TEXT_COLOR, r.w - px(18));
  }

  // content, clipped
  {
    SDL_Rect clip = L.content;
    SDL_RenderSetClipRect(renderer_, &clip);
    for (const Item& item : L.items) {
      if (item.rect.y + item.rect.h < L.content.y || item.rect.y > L.content.y + L.content.h) {
        continue;
      }
      draw_item(item);
    }
    if (L.content_height > L.content.h) {
      const int track_w = px(4);
      const SDL_Rect track{L.content.x + L.content.w - px(10), L.content.y + px(6), track_w, L.content.h - px(12)};
      fill(track, SEPARATOR_COLOR);
      const double visible = static_cast<double>(L.content.h) / static_cast<double>(L.content_height);
      const int thumb_h = std::max(px(24), static_cast<int>(std::lround(track.h * visible)));
      const int range = std::max(1, L.content_height - L.content.h);
      const int thumb_y = track.y + static_cast<int>(std::lround(static_cast<double>(track.h - thumb_h) * static_cast<double>(scroll_) / static_cast<double>(range)));
      fill({track.x, thumb_y, track_w, thumb_h}, PANEL_BORDER_COLOR);
    }
    SDL_RenderSetClipRect(renderer_, nullptr);
  }

  // footer
  fill(L.footer, FOOTER_COLOR);
  fill({L.footer.x, L.footer.y, L.footer.w, 1}, PANEL_BORDER_COLOR);
  {
    for (int i = 0; i < 3; ++i) {
      const SDL_Rect& r = i == 0 ? L.restart_button : (i == 1 ? L.reset_button : L.close_button);
      if (r.w <= 0) {
        continue;  // Restart now: no change waits for a restart
      }
      const bool enabled = i != 1 || tab_ != SettingsTab::About;  // the About tab has no settings to reset (it has Reset all)
      fill(r, enabled && inside(r, mouse_x_, mouse_y_) ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
      outline(r, CHOICE_BORDER_COLOR);
      draw_text_centered(Role::Control, i == 0 ? "Restart now" : (i == 1 ? "Reset this tab" : "Close (Esc)"), r, enabled ? CHOICE_TEXT_COLOR : DISABLED_TEXT_COLOR);
    }
  }

  // outline of the dialog last, over the edges of header, tabs and footer
  outline(L.dialog, PANEL_BORDER_COLOR);

  if (had_clip == SDL_TRUE) {
    SDL_RenderSetClipRect(renderer_, &previous_clip);
  }
  SDL_SetRenderDrawBlendMode(renderer_, previous_blend);
}

void SettingsDialog::emit(const SettingDescriptor& descriptor, const std::string& value, bool reset) {
  changes_.push_back(SettingChange{descriptor.id, descriptor.key, value, reset});
}

void SettingsDialog::reset_current_tab() {
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (d.tab == tab_ && d.kind != SettingKind::Button && !d.session) {
      emit(d, d.default_value, true);
    }
  }
}

bool SettingsDialog::click_item(const Item& item, int x, int y, bool reset_all_was_armed) {
  if (item.type != Item::Type::Row || item.descriptor == nullptr) {
    return false;
  }
  const SettingDescriptor& d = *item.descriptor;
  if (item.disabled) {
    return false;
  }
  const std::string value = current_value(d);
  switch (d.kind) {
    case SettingKind::Choice:
    case SettingKind::IconChoice:
      if (item.companion != nullptr && inside(item.companion_part, x, y)) {
        emit(*item.companion, current_value(*item.companion) == "on" ? "off" : "on");
        return true;
      }
      for (size_t i = 0; i < item.parts.size(); ++i) {
        if (inside(item.parts[i], x, y)) {
          if (d.choice_values[i] != value || d.choice_values[i] == d.reselect_value) {
            emit(d, d.choice_values[i]);
          }
          return true;
        }
      }
      return false;
    case SettingKind::Toggle: {
      if (!item.members.empty()) {
        for (size_t i = 0; i < item.parts.size() && i < item.members.size(); ++i) {
          if (inside(item.parts[i], x, y)) {
            const SettingDescriptor& member = *item.members[i];
            emit(member, current_value(member) == "on" ? "off" : "on");
            return true;
          }
        }
        return false;
      }
      SDL_Rect hit = item.parts[0];
      hit.x -= px(4);
      hit.y -= px(4);
      hit.w += px(8);
      hit.h += px(8);
      if (inside(hit, x, y)) {
        emit(d, value == "on" ? "off" : "on");
        return true;
      }
      return false;
    }
    case SettingKind::Stepper: {
      if (item.has_auto_button && inside(item.companion_part, x, y)) {
        if (!snapshot_.is_automatic(d.id)) {
          emit(d, "auto");
        }
        return true;
      }
      int direction = 0;
      if (inside(item.parts[0], x, y)) {
        direction = -1;
      } else if (inside(item.parts[2], x, y)) {
        direction = 1;
      } else {
        return false;
      }
      const double current = stepper_number(d, value);
      double next = current + direction * d.step;
      if (d.skip_zero && std::abs(next) < d.step / 2.0) {
        next = direction * d.step;
      }
      next = std::max(d.min_value, std::min(d.max_value, next));
      const std::string text = format_stepper_value(d, next);
      if (text != format_stepper_value(d, current)) {
        emit(d, text);
      }
      return true;
    }
    case SettingKind::Button: {
      if (!item.members.empty()) {
        for (size_t i = 0; i < item.parts.size() && i < item.members.size(); ++i) {
          if (item.parts[i].w > 0 && inside(item.parts[i], x, y)) {
            changes_.push_back(SettingChange{item.members[i]->id, std::string(), std::string(), false});
            return true;
          }
        }
        return false;
      }
      if (item.parts.empty() || !inside(item.parts[0], x, y)) {
        return false;
      }
      if (d.id == SettingId::AboutResetAll) {
        // The first click arms the button, the second one (right after it) resets.
        if (!reset_all_was_armed) {
          reset_all_armed_ = true;
          return true;
        }
      }
      changes_.push_back(SettingChange{d.id, std::string(), std::string(), false});
      return true;
    }
  }
  return false;
}

bool SettingsDialog::handle_click(int x, int y) {
  compute_layout();
  const Layout& L = layout_;
  const bool reset_all_was_armed = reset_all_armed_;
  reset_all_armed_ = false;  // any other click cancels the confirmation
  if (inside(L.close_cross, x, y) || inside(L.close_button, x, y)) {
    close();
    return true;
  }
  if (inside(L.reset_button, x, y)) {
    if (tab_ != SettingsTab::About) {
      reset_current_tab();
    }
    return true;
  }
  if (L.restart_button.w > 0 && inside(L.restart_button, x, y)) {
    restart_requested_ = true;
    return true;
  }
  for (int i = 0; i < SETTINGS_TAB_COUNT; ++i) {
    if (inside(L.tabs[i], x, y)) {
      select_tab(static_cast<SettingsTab>(i));
      return true;
    }
  }
  if (inside(L.content, x, y)) {
    for (const Item& item : L.items) {
      if (click_item(item, x, y, reset_all_was_armed)) {
        return true;
      }
    }
  }
  return true;  // a click anywhere else is swallowed: the dialog is modal
}

bool SettingsDialog::handle_event(const SDL_Event& event) {
  if (popover_open_) {
    return handle_popover_event(event);
  }
  if (!open_) {
    if (swallow_release_) {
      // The release of a left click the popover consumed. A new press first forgets it, so a lost release can never eat a later one.
      if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
        swallow_release_ = false;
        return true;
      }
      if (event.type == SDL_MOUSEBUTTONDOWN) {
        swallow_release_ = false;
      }
    }
    return false;
  }
  switch (event.type) {
    case SDL_MOUSEMOTION:
      mouse_x_ = event.motion.x;
      mouse_y_ = event.motion.y;
      return true;
    case SDL_MOUSEBUTTONDOWN:
      mouse_x_ = event.button.x;
      mouse_y_ = event.button.y;
      if (event.button.button == SDL_BUTTON_LEFT) {
        return handle_click(event.button.x, event.button.y);
      }
      return true;
    case SDL_MOUSEWHEEL: {
      compute_layout();
      if (layout_.content_height > layout_.content.h && event.wheel.y != 0) {
        const int direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
        scroll_by(-direction * event.wheel.y * px(ROW_H));
      }
      return true;
    }
    case SDL_KEYDOWN: {
      compute_layout();
      switch (event.key.keysym.sym) {
        case SDLK_ESCAPE:
          close();
          break;
        case SDLK_UP:
          scroll_by(-px(ROW_H / 2));
          break;
        case SDLK_DOWN:
          scroll_by(px(ROW_H / 2));
          break;
        case SDLK_PAGEUP:
          scroll_by(-layout_.content.h * 9 / 10);
          break;
        case SDLK_PAGEDOWN:
          scroll_by(layout_.content.h * 9 / 10);
          break;
        case SDLK_HOME:
          scroll_by(-layout_.content_height);
          break;
        case SDLK_END:
          scroll_by(layout_.content_height);
          break;
        default:
          break;
      }
      return true;
    }
    default:
      return false;
  }
}

// ---- Quick settings popover ----

namespace {

constexpr int POP_W = 400;
constexpr int POP_PAD = 16;
constexpr int POP_HEADER_H = 42;
constexpr int POP_SECTION_H = 26;
constexpr int POP_ROW_H = 36;
constexpr int POP_FOOTER_H = 60;
constexpr int POP_POINTER_H = 9;  // the pointer is a triangle this high and twice as wide
constexpr int POP_GAP = 5;        // between the tip of the pointer and the gear button
constexpr int POP_MARGIN = 8;     // from the window edges, pixels, not scaled
constexpr float POP_MIN_SCALE = 0.7F;
constexpr size_t POP_NOTE_MAX_LINES = 2;

// The rows of the popover, in order. The shortcuts are the keys of the keyboard handler of Display (checked against src/controls.cpp).
struct PopoverRowSpec {
  const char* section;
  SettingId id;
  const char* label;
  const char* shortcut;
  std::vector<std::string> choices;  // the shown options when they differ from the descriptor's (shorter)
};

const std::vector<PopoverRowSpec>& popover_rows() {
  static const std::vector<PopoverRowSpec> rows = {
      {"PICTURE", SettingId::ToneMode, "Tone", "Ctrl+T", {"Mobius", "BT.2390", "Off"}},
      {"PICTURE", SettingId::ToneExposure, "Exposure", "Ctrl+B", {}},
      {"PICTURE", SettingId::Dither, "8-bit dither", "G", {}},
      {"PICTURE", SettingId::TextureFiltering, "Texture", "T", {}},
      {"PICTURE", SettingId::DisplayMode, "Layout", "Shift+M", {}},
      {"NAVIGATION", SettingId::SeekAccuracy, "Seek accuracy", "F4", {}},
      {"NAVIGATION", SettingId::LoopNow, "Loop", "", {}},
  };
  return rows;
}

SDL_Color status_dot_color(const std::string& state) {
  return state == "ok" ? SDL_Color{108, 200, 130, 255} : (state == "warn" ? SDL_Color{240, 189, 102, 255} : SDL_Color{110, 119, 128, 255});
}

void shift_rect(SDL_Rect* rect, const int dx, const int dy) {
  rect->x += dx;
  rect->y += dy;
}

}  // namespace

bool SettingsDialog::open_popover(const SDL_Rect& anchor) {
  popover_anchor_ = anchor;
  open_ = false;
  reset_all_armed_ = false;
  swallow_release_ = false;
  all_settings_requested_ = false;
  popover_open_ = true;
  compute_layout();
  if (!layout_.popover_fits) {
    popover_open_ = false;
    return false;
  }
  return true;
}

void SettingsDialog::close_popover() {
  popover_open_ = false;
}

bool SettingsDialog::take_all_settings_request() {
  const bool requested = all_settings_requested_;
  all_settings_requested_ = false;
  return requested;
}

bool SettingsDialog::take_restart_request() {
  const bool requested = restart_requested_;
  restart_requested_ = false;
  return requested;
}

SDL_Rect SettingsDialog::popover_rect() {
  if (!popover_open_) {
    return SDL_Rect{0, 0, 0, 0};
  }
  compute_layout();
  return layout_.dialog;
}

SDL_Rect SettingsDialog::popover_link_rect() {
  if (!popover_open_) {
    return SDL_Rect{0, 0, 0, 0};
  }
  compute_layout();
  return layout_.popover_link;
}

// Greedy word wrap on spaces; what does not fit in max_lines ends with "...".
std::vector<std::string> SettingsDialog::wrap_text(Role role, const std::string& text, int max_width, size_t max_lines) {
  std::vector<std::string> lines;
  std::string line;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find(' ', pos);
    if (end == std::string::npos) {
      end = text.size();
    }
    const std::string word = text.substr(pos, end - pos);
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (!line.empty() && text_width(role, candidate) > max_width && lines.size() + 1 < max_lines) {
      lines.push_back(line);
      line = word;
    } else {
      line = candidate;
    }
    pos = end + 1;
  }
  if (!line.empty()) {
    lines.push_back(line);
  }
  for (std::string& l : lines) {
    l = fit_text(role, l, max_width);
  }
  return lines;
}

void SettingsDialog::compute_popover_layout() {
  int window_w = 0;
  int window_h = 0;
  SDL_GetRendererOutputSize(renderer_, &window_w, &window_h);
  window_w = std::max(window_w, 1);
  window_h = std::max(window_h, 1);

  Layout& L = layout_;
  L.window_w = window_w;
  L.window_h = window_h;
  L.items.clear();

  const float fit_w = static_cast<float>(window_w - 2 * POP_MARGIN) / static_cast<float>(POP_W);
  const int space_above = std::max(1, popover_anchor_.y - POP_MARGIN);
  float scale = std::max(0.5F, std::min(scale_, fit_w));
  // The scale that fitted last time for the same window, anchor and rows starts the search, so a steady popover does not reopen fonts.
  const unsigned long long key = (static_cast<unsigned long long>(window_w) << 40) ^ (static_cast<unsigned long long>(window_h) << 24) ^ (static_cast<unsigned long long>(popover_anchor_.y) << 8) ^
                                 static_cast<unsigned long long>(scale_ * 100.0F) ^ (static_cast<unsigned long long>(snapshot_.disabled.size()) << 4) ^ (static_cast<unsigned long long>(popover_anchor_.x) << 52);
  if (popover_scale_ > 0.0F && key == popover_scale_key_) {
    scale = std::min(scale, popover_scale_);
  }

  int total_h = 0;  // panel plus pointer plus gap, at the current scale
  int panel_h = 0;
  for (int attempt = 0; attempt < 6; ++attempt) {
    L.scale = scale;
    rebuild_fonts(scale);
    L.items.clear();

    const int pw = px(POP_W);
    const int x0 = px(POP_PAD);
    const int x1 = pw - px(POP_PAD);
    const int hint_h = font(Role::Hint) != nullptr ? TTF_FontHeight(font(Role::Hint)) : px(14);
    int y = 0;

    L.popover_header = {0, 0, pw, px(POP_HEADER_H)};
    {
      const int link_w = text_width(Role::Control, shown_text(Role::Control, "All settings" "…")) + px(16);
      const int link_h = px(26);
      L.popover_link = {x1 - link_w + px(8), (px(POP_HEADER_H) - link_h) / 2, link_w, link_h};
    }
    y = px(POP_HEADER_H);

    std::string last_section;
    for (const PopoverRowSpec& spec : popover_rows()) {
      const SettingDescriptor* descriptor = find_setting_descriptor(spec.id);
      if (descriptor == nullptr) {
        continue;
      }
      if (last_section != spec.section) {
        Item section;
        section.type = Item::Type::Section;
        section.text = spec.section;
        section.rect = {x0, y, x1 - x0, px(POP_SECTION_H)};
        y += px(POP_SECTION_H);
        L.items.push_back(section);
        last_section = spec.section;
      }
      Item item;
      item.type = Item::Type::Row;
      item.descriptor = descriptor;
      item.label = spec.label;
      item.shortcut = spec.shortcut;
      item.choice_labels = spec.choices.empty() ? descriptor->choices : spec.choices;
      const auto disabled_it = snapshot_.disabled.find(descriptor->id);
      item.disabled = disabled_it != snapshot_.disabled.end();
      if (item.disabled) {
        item.note_lines = wrap_text(Role::Hint, disabled_it->second, x1 - x0, POP_NOTE_MAX_LINES);
      }
      const int note_h = item.note_lines.empty() ? 0 : static_cast<int>(item.note_lines.size()) * hint_h + (static_cast<int>(item.note_lines.size()) - 1) * px(1) + px(5);
      item.main_h = px(POP_ROW_H);
      item.rect = {x0, y, x1 - x0, item.main_h + note_h};
      y += item.rect.h;

      const int row_mid = item.rect.y + item.main_h / 2;
      int control_left = x1;
      place_controls(item, *descriptor, false, row_mid, x1, &control_left);
      item.label_area = {x0, item.rect.y, std::max(px(40), control_left - px(12) - x0), item.main_h};
      L.items.push_back(item);
    }

    // Footer: the Explorer menu status on the left, Register or Unregister on the right.
    {
      const SettingDescriptor* reg = find_setting_descriptor(SettingId::ExplorerRegister);
      const SettingDescriptor* unreg = find_setting_descriptor(SettingId::ExplorerUnregister);
      L.popover_footer = {0, y, pw, px(POP_FOOTER_H)};
      if (reg != nullptr && unreg != nullptr) {
        Item footer;
        footer.type = Item::Type::Row;
        footer.descriptor = reg;
        footer.members = {reg, unreg};
        footer.rect = L.popover_footer;
        footer.main_h = footer.rect.h;
        const int row_mid = footer.rect.y + footer.rect.h / 2;
        int control_left = x1;
        place_controls(footer, *reg, true, row_mid, x1, &control_left);
        footer.label_area = {x0, footer.rect.y, std::max(px(40), control_left - px(12) - x0), footer.rect.h};
        L.items.push_back(footer);
      }
      y += px(POP_FOOTER_H);
    }
    panel_h = y;
    total_h = panel_h + px(POP_POINTER_H) + px(POP_GAP);
    if (total_h <= space_above || scale <= 0.5F + 0.001F) {
      break;
    }
    scale = std::max(0.5F, scale * static_cast<float>(space_above) / static_cast<float>(total_h) * 0.995F);
  }
  L.popover_fits = total_h <= space_above && L.scale >= POP_MIN_SCALE;
  popover_scale_ = L.scale;
  popover_scale_key_ = key;
  L.pointer_h = px(POP_POINTER_H);

  // Position: above the gear, the pointer at the centre of the gear, inside the window.
  const int pw = px(POP_W);
  const int anchor_cx = popover_anchor_.x + popover_anchor_.w / 2;
  int x = anchor_cx - pw + px(40);
  x = std::max(POP_MARGIN, std::min(x, window_w - POP_MARGIN - pw));
  int y = popover_anchor_.y - px(POP_GAP) - px(POP_POINTER_H) - panel_h;
  y = std::max(POP_MARGIN, y);
  L.dialog = {x, y, pw, panel_h};
  L.content = L.dialog;
  L.content_height = panel_h;
  L.pointer_x = std::max(x + px(18), std::min(anchor_cx, x + pw - px(18)));
  for (Item& item : L.items) {
    shift_rect(&item.rect, x, y);
    shift_rect(&item.label_area, x, y);
    for (SDL_Rect& part : item.parts) {
      if (part.w > 0) {
        shift_rect(&part, x, y);
      }
    }
    if (item.companion_part.w > 0) {
      shift_rect(&item.companion_part, x, y);
    }
  }
  shift_rect(&L.popover_header, x, y);
  shift_rect(&L.popover_link, x, y);
  shift_rect(&L.popover_footer, x, y);
}

void SettingsDialog::draw_shortcut_chip(const Item& item, const int x, const int center_y) {
  const int text_w = text_width(Role::Tiny, item.shortcut);
  const int text_h = TTF_FontHeight(font(Role::Tiny));
  const int pad_x = px(5);
  const SDL_Rect chip{x, center_y - (text_h + px(2)) / 2, text_w + 2 * pad_x, text_h + px(2)};
  if (chip.x + chip.w > item.label_area.x + item.label_area.w) {
    return;  // no room: the row keeps its label and controls
  }
  fill(chip, FOOTER_COLOR);
  outline(chip, item.disabled ? SEPARATOR_COLOR : CHOICE_BORDER_COLOR);
  draw_text(Role::Tiny, item.shortcut, chip.x + pad_x, chip.y + px(1), item.disabled ? DISABLED_TEXT_COLOR : HINT_COLOR);
}

void SettingsDialog::draw_popover_footer(const Item& item) {
  const SDL_Rect& r = item.rect;
  fill(r, FOOTER_COLOR);
  fill({r.x, r.y, r.w, 1}, PANEL_BORDER_COLOR);
  const std::string state = snapshot_.status.count(SettingId::ExplorerRegister) != 0 ? snapshot_.status.at(SettingId::ExplorerRegister) : std::string();
  const auto label_it = snapshot_.labels.find(SettingId::ExplorerRegister);
  const std::string status_text = label_it != snapshot_.labels.end() ? label_it->second : std::string("Not registered");
  const int label_h = TTF_FontHeight(font(Role::Label));
  const int hint_h = TTF_FontHeight(font(Role::Hint));
  // A long status ("Registered for another copy") wraps onto a second line beside the buttons.
  const int dot_w = 2 * px(5) + px(7);
  const std::vector<std::string> status_lines = wrap_text(Role::Hint, status_text, std::max(px(20), item.label_area.w - dot_w), 2);
  const int block = label_h + px(3) + std::max<int>(1, static_cast<int>(status_lines.size())) * hint_h;
  const int y = r.y + (r.h - block) / 2;
  draw_text(Role::Label, "Explorer menu", item.label_area.x, y, LABEL_COLOR, item.label_area.w);
  const int radius = px(5);
  const SDL_Color dot = status_dot_color(state);
  const int cx = item.label_area.x + radius;
  const int cy = y + label_h + px(3) + hint_h / 2;
  SDL_SetRenderDrawColor(renderer_, dot.r, dot.g, dot.b, 255);
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      if (dx * dx + dy * dy <= radius * radius + radius / 2) {
        SDL_RenderDrawPoint(renderer_, cx + dx, cy + dy);
      }
    }
  }
  for (size_t i = 0; i < status_lines.size(); ++i) {
    draw_text(Role::Hint, status_lines[i], item.label_area.x + dot_w, y + label_h + px(3) + static_cast<int>(i) * hint_h, HINT_COLOR, item.label_area.w - dot_w);
  }
  for (size_t i = 0; i < item.parts.size() && i < item.members.size(); ++i) {
    const SDL_Rect& b = item.parts[i];
    if (b.w == 0) {
      continue;
    }
    const bool hovered = inside(b, mouse_x_, mouse_y_);
    fill(b, hovered ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
    outline(b, CHOICE_BORDER_COLOR);
    draw_text_centered(Role::Control, shown_text(Role::Control, button_text(*item.members[i])), b, CHOICE_TEXT_COLOR);
  }
}

void SettingsDialog::render_popover() {
  compute_layout();
  const Layout& L = layout_;

  SDL_BlendMode previous_blend = SDL_BLENDMODE_NONE;
  SDL_GetRenderDrawBlendMode(renderer_, &previous_blend);
  const SDL_bool had_clip = SDL_RenderIsClipEnabled(renderer_);
  SDL_Rect previous_clip{0, 0, 0, 0};
  if (had_clip == SDL_TRUE) {
    SDL_RenderGetClipRect(renderer_, &previous_clip);
  }
  SDL_RenderSetClipRect(renderer_, nullptr);
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

  const SDL_Rect pop = L.dialog;
  // A soft shadow (the video behind stays visible and undimmed).
  for (int i = 1; i <= 4; ++i) {
    fill({pop.x - px(i), pop.y - px(i) + px(3), pop.w + 2 * px(i), pop.h + 2 * px(i)}, SDL_Color{0, 0, 0, 22});
  }
  fill(pop, PANEL_COLOR);

  // header: title and the link to the dialog
  const SDL_Rect header{pop.x, pop.y, pop.w, px(POP_HEADER_H)};
  fill(header, HEADER_COLOR);
  fill({header.x, header.y + header.h - 1, header.w, 1}, PANEL_BORDER_COLOR);
  {
    const int h = TTF_FontHeight(font(Role::Title));
    draw_text(Role::Title, "Quick settings", header.x + px(POP_PAD), header.y + (header.h - h) / 2, LABEL_COLOR, std::max(px(40), L.popover_link.x - header.x - px(POP_PAD) - px(8)));
    const SDL_Rect link = L.popover_link;
    const bool hovered = inside(link, mouse_x_, mouse_y_);
    if (hovered) {
      fill(link, CHOICE_HOVER_COLOR);
    }
    const std::string text = shown_text(Role::Control, "All settings" "…");
    const int tw = text_width(Role::Control, text);
    const int th = TTF_FontHeight(font(Role::Control));
    const int tx = link.x + (link.w - tw) / 2;
    const int ty = link.y + (link.h - th) / 2;
    draw_text(Role::Control, text, tx, ty, AMBER_TEXT_COLOR);
    fill({tx, ty + th - px(1), tw, 1}, hovered ? AMBER_TEXT_COLOR : with_alpha(AMBER_TEXT_COLOR, 90));
  }

  SDL_RenderSetClipRect(renderer_, &pop);
  for (const Item& item : L.items) {
    if (item.type == Item::Type::Row && item.descriptor != nullptr && item.descriptor->id == SettingId::ExplorerRegister) {
      draw_popover_footer(item);
    } else {
      draw_item(item);
    }
  }
  SDL_RenderSetClipRect(renderer_, nullptr);

  outline(pop, PANEL_BORDER_COLOR);

  // The pointer: a triangle below the footer, its tip at the gear.
  {
    const int h = L.pointer_h;
    const int tip_x = L.pointer_x;
    const int top = pop.y + pop.h;
    for (int row = 0; row < h; ++row) {
      const int half = h - row - 1;  // half width of the triangle on this line: widest at the panel edge
      fill({tip_x - half, top + row, 2 * half + 1, 1}, FOOTER_COLOR);
    }
    SDL_SetRenderDrawColor(renderer_, PANEL_BORDER_COLOR.r, PANEL_BORDER_COLOR.g, PANEL_BORDER_COLOR.b, 255);
    SDL_RenderDrawLine(renderer_, tip_x - h, top - 1, tip_x, top + h - 1);
    SDL_RenderDrawLine(renderer_, tip_x + h, top - 1, tip_x, top + h - 1);
    // open the border where the pointer meets the panel
    fill({tip_x - h + 1, top - 1, 2 * h - 1, 1}, FOOTER_COLOR);
  }

  if (had_clip == SDL_TRUE) {
    SDL_RenderSetClipRect(renderer_, &previous_clip);
  }
  SDL_SetRenderDrawBlendMode(renderer_, previous_blend);
}

bool SettingsDialog::handle_popover_event(const SDL_Event& event) {
  switch (event.type) {
    case SDL_MOUSEMOTION: {
      mouse_x_ = event.motion.x;
      mouse_y_ = event.motion.y;
      compute_layout();
      return inside(layout_.dialog, mouse_x_, mouse_y_);
    }
    case SDL_MOUSEBUTTONDOWN: {
      mouse_x_ = event.button.x;
      mouse_y_ = event.button.y;
      compute_layout();
      const bool in_popover = inside(layout_.dialog, mouse_x_, mouse_y_);
      if (event.button.button != SDL_BUTTON_LEFT) {
        if (!in_popover) {
          close_popover();  // a right or middle click elsewhere still pans or zooms the video
          return false;
        }
        return true;
      }
      swallow_release_ = true;
      if (!in_popover) {
        close_popover();
        return true;
      }
      if (inside(layout_.popover_link, mouse_x_, mouse_y_)) {
        all_settings_requested_ = true;
        close_popover();
        return true;
      }
      for (const Item& item : layout_.items) {
        if (click_item(item, mouse_x_, mouse_y_, false)) {
          break;
        }
      }
      return true;
    }
    case SDL_MOUSEBUTTONUP:
      if (event.button.button == SDL_BUTTON_LEFT && swallow_release_) {
        swallow_release_ = false;
        return true;
      }
      compute_layout();
      return inside(layout_.dialog, event.button.x, event.button.y);
    case SDL_MOUSEWHEEL:
      compute_layout();
      return inside(layout_.dialog, mouse_x_, mouse_y_);
    case SDL_KEYDOWN:
      if (event.key.keysym.sym == SDLK_ESCAPE) {
        close_popover();
        return true;
      }
      return false;
    default:
      return false;
  }
}
