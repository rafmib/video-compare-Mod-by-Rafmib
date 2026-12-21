// Tests of the settings dialog: hit-testing, keyboard and wheel handling,
// and a software-rendered picture of every tab.
//
// Run with a folder argument (or the environment variable SETTINGS_DIALOG_PNG_DIR) to also write one PNG per tab and
// window configuration into that folder, for a visual review.
#define SDL_MAIN_HANDLED
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "display_scale.h"
#include "font_selection.h"
#include "settings_dialog.h"
#include "stb_image_write.h"

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
  }
}

struct Canvas {
  SDL_Surface* surface{nullptr};
  SDL_Renderer* renderer{nullptr};
  int w{0};
  int h{0};

  Canvas(int width, int height) : w{width}, h{height} {
    surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    renderer = surface != nullptr ? SDL_CreateSoftwareRenderer(surface) : nullptr;
  }
  ~Canvas() {
    if (renderer != nullptr) {
      SDL_DestroyRenderer(renderer);
    }
    if (surface != nullptr) {
      SDL_FreeSurface(surface);
    }
  }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
};

// A stand-in for the video and the transport bar behind the dialog.
void paint_background(Canvas& canvas) {
  SDL_SetRenderDrawBlendMode(canvas.renderer, SDL_BLENDMODE_NONE);
  for (int y = 0; y < canvas.h; y += 4) {
    const Uint8 v = static_cast<Uint8>(40 + (y * 120) / canvas.h);
    SDL_SetRenderDrawColor(canvas.renderer, v, static_cast<Uint8>(v / 2 + 30), static_cast<Uint8>(200 - v), 255);
    const SDL_Rect band{0, y, canvas.w, 4};
    SDL_RenderFillRect(canvas.renderer, &band);
  }
  SDL_SetRenderDrawColor(canvas.renderer, 255, 255, 255, 255);
  SDL_RenderDrawLine(canvas.renderer, canvas.w / 2, 0, canvas.w / 2, canvas.h - 92);
  SDL_SetRenderDrawColor(canvas.renderer, 24, 28, 31, 255);
  const SDL_Rect bar{0, canvas.h - 92, canvas.w, 92};
  SDL_RenderFillRect(canvas.renderer, &bar);
}

bool write_png(Canvas& canvas, const std::string& path) {
  std::vector<unsigned char> pixels(static_cast<size_t>(canvas.w) * static_cast<size_t>(canvas.h) * 4);
  // ABGR8888 packed on a little-endian machine is the byte order R, G, B, A.
  if (SDL_RenderReadPixels(canvas.renderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels.data(), canvas.w * 4) != 0) {
    return false;
  }
  return stbi_write_png(path.c_str(), canvas.w, canvas.h, 4, pixels.data(), canvas.w * 4) != 0;
}

SDL_Event mouse_down(int x, int y, Uint8 button = SDL_BUTTON_LEFT) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_MOUSEBUTTONDOWN;
  e.button.button = button;
  e.button.x = x;
  e.button.y = y;
  return e;
}

SDL_Event mouse_up(int x, int y) {
  SDL_Event e = mouse_down(x, y);
  e.type = SDL_MOUSEBUTTONUP;
  return e;
}

SDL_Event mouse_move(int x, int y) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_MOUSEMOTION;
  e.motion.x = x;
  e.motion.y = y;
  return e;
}

SDL_Event wheel(int y) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_MOUSEWHEEL;
  e.wheel.y = y;
  e.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
  return e;
}

SDL_Event key_down(SDL_Keycode key) {
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_KEYDOWN;
  e.key.keysym.sym = key;
  return e;
}

SDL_Event key_up(SDL_Keycode key) {
  SDL_Event e = key_down(key);
  e.type = SDL_KEYUP;
  return e;
}

void click(SettingsDialog& dialog, const SDL_Rect& rect) {
  const SDL_Event e = mouse_down(rect.x + rect.w / 2, rect.y + rect.h / 2);
  dialog.handle_event(e);
}

// The texts Display gives the About tab.
void add_about_texts(SettingsSnapshot& snapshot) {
  snapshot.set_label(SettingId::AboutCopyVersion, "video-compare 20261123-sarajevo [Mod by Rafmib]");
  snapshot.set_hint(SettingId::AboutCopyVersion, "FFmpeg 9.1-full_build-www.gyan.dev\nSDL 2.32.10, SDL_ttf 2.24.0");
  snapshot.set_hint(SettingId::AboutSettingsFolder, "D:/Settings/Roaming/video-compare/settings.ini");
}

// What Display::fill_update_snapshot gives the UPDATES rows when an update is waiting.
void add_available_update(SettingsSnapshot& snapshot) {
  snapshot.set_label(SettingId::AboutUpdateCheck, "Update available: 20261201-mod.1");
  snapshot.set_status(SettingId::AboutUpdateCheck, "warn");
  snapshot.set_hint(SettingId::AboutUpdateCheck, "Current version 20261123-mod.1. Download: 21.4 MB (with the FFmpeg libraries)\nAdds an updater, a file picker and the Update chip.\nFixes the Explorer menu order.\nSeveral smaller fixes.");
  snapshot.set_button(SettingId::AboutUpdateCheck, "Check now");
  snapshot.set_button(SettingId::AboutUpdateInstall, "Install");
}

// A copy that cannot update: no buttons, the automatic check greyed.
void add_inactive_update(SettingsSnapshot& snapshot) {
  snapshot.set_label(SettingId::AboutUpdateCheck, "Updates are not available for this copy");
  snapshot.set_status(SettingId::AboutUpdateCheck, "off");
  snapshot.set_hint(SettingId::AboutUpdateCheck, "No installed.txt or portable.txt next to the program.");
  snapshot.set_button(SettingId::AboutUpdateCheck, "");
  snapshot.set_button(SettingId::AboutUpdateInstall, "");
  snapshot.set_disabled(SettingId::UpdateAuto, "Updates are not available for this copy");
}

SettingsSnapshot defaults_snapshot() {
  SettingsSnapshot snapshot;
  for (const SettingDescriptor& d : settings_descriptors()) {
    snapshot.set(d.id, d.default_value);
  }
  // Display gives the effective UI scale and says that it is automatic.
  snapshot.set(SettingId::UiScale, "1.00");
  snapshot.set_automatic(SettingId::UiScale, true);
  add_about_texts(snapshot);
  set_explorer_registration_snapshot(&snapshot, "none", "");
  set_hw_decoder_snapshot(&snapshot, "d3d11va", "d3d11va");
  return snapshot;
}

// Non-default values everywhere, so every control shows its "current" look.
SettingsSnapshot varied_snapshot() {
  SettingsSnapshot snapshot = defaults_snapshot();
  snapshot.set(SettingId::DisplayMode, "vstack");
  snapshot.set(SettingId::AspectLock, "window");
  snapshot.set(SettingId::UiScale, "1.25");
  snapshot.set(SettingId::HighDpi, "off");
  snapshot.set_automatic(SettingId::UiScale, true);
  snapshot.set(SettingId::InterfaceFont, "inter");
  snapshot.set(SettingId::AppIcon, "split");
  snapshot.set(SettingId::TextureFiltering, "on");
  snapshot.set(SettingId::InputAlignment, "on");
  snapshot.set(SettingId::ToneMode, "bt2390");
  snapshot.set(SettingId::ToneExposure, "1.5");
  snapshot.set(SettingId::TonePeakNits, "4000");
  snapshot.set(SettingId::ToneLook, "on");
  snapshot.set(SettingId::Dither, "off");
  snapshot.set(SettingId::SeekMode, "legacy");
  snapshot.set(SettingId::SeekAccuracy, "exact");
  snapshot.set(SettingId::AutoLoop, "pp");
  snapshot.set(SettingId::LoopNow, "pp");
  snapshot.set(SettingId::WheelSensitivity, "-1.0");
  snapshot.set(SettingId::ShowRates, "on");
  snapshot.set(SettingId::WindowSizeAtStart, "fit");
  snapshot.set(SettingId::StartFullscreen, "off");
  snapshot.set(SettingId::TenBpc, "on");
  snapshot.set(SettingId::AutoCrop, "dimension");
  snapshot.set(SettingId::FrameBufferSize, "100");
  snapshot.set(SettingId::FrameBufferOnDemand, "on");
  snapshot.set(SettingId::HwAccel, "cuda");
  snapshot.set(SettingId::HistogramWindow, "on");
  snapshot.set(SettingId::VectorscopeWindow, "off");
  snapshot.set(SettingId::WaveformWindow, "on");
  // On-demand history is saved on, so Auto-loop is greyed with its reason.
  snapshot.set_disabled(SettingId::AutoLoop, "Not available with 'Rebuild history on demand' (Performance tab)");
  // Explorer menu: registered, entries at top level, one entry and two file types changed.
  set_explorer_registration_snapshot(&snapshot, "registered", "");
  snapshot.set(SettingId::ExplorerPlacement, "top");
  snapshot.set(SettingId::ExplorerEntryCompareWith, "off");
  snapshot.set(SettingId::ExplorerExtTs, "off");
  snapshot.set(SettingId::ExplorerExtAvi, "on");
  add_available_update(snapshot);
  set_hw_decoder_snapshot(&snapshot, "d3d11va", "None");
  return snapshot;
}


FontSelection bundled_font() {
  return FontSelection{FontMode::SourceCodePro, {}};
}

void test_hit_testing() {
  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  dialog.open();
  dialog.set_snapshot(defaults_snapshot());

  // Dialog geometry: 900 x 620 centred at scale 1.
  const SDL_Rect box = dialog.dialog_rect();
  check(box.w == 900 && box.h == 620, "dialog is 900 x 620 at scale 1 in a large window");
  check(box.x == (1280 - 900) / 2 && box.y == (720 - 620) / 2, "dialog is centred");
  check(dialog.max_scroll() == 0, "the Display tab fits in the content area of a large window");

  SDL_Rect rect{};
  check(dialog.control_rect(SettingId::DisplayMode, 1, &rect), "display mode choice 1 is shown");
  click(dialog, rect);
  std::vector<SettingChange> changes = dialog.take_changes();
  check(changes.size() == 1, "one click on a choice gives one change");
  if (changes.size() == 1) {
    check(changes[0].id == SettingId::DisplayMode && changes[0].key == "display-mode" && changes[0].value == "vstack" && !changes[0].reset, "clicking V-stack gives display-mode = vstack");
  }

  // The current value gives no change.
  check(dialog.control_rect(SettingId::DisplayMode, 0, &rect), "display mode choice 0 is shown");
  click(dialog, rect);
  check(dialog.take_changes().empty(), "clicking the current choice gives no change");

  // A choice written as on/off.
  check(dialog.control_rect(SettingId::TextureFiltering, 1, &rect), "texture filtering choice 1 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "bilinear-texture" && changes[0].value == "on", "clicking Bilinear gives bilinear-texture = on");

  // The interface font: Segoe UI only where its files exist, then Inter, Source Code Pro and the file picker.
  {
    const SettingDescriptor* font = find_setting_descriptor(SettingId::InterfaceFont);
    check(font != nullptr && font->key == "font" && font->live && font->kind == SettingKind::Choice && font->tab == SettingsTab::Display, "the interface font is a Live choice of the Display tab with the key font");
    if (font != nullptr) {
      const bool segoe = segoe_ui_available();
      const size_t expected_count = segoe ? 4U : 3U;
      check(font->choices.size() == expected_count && font->choice_values.size() == expected_count, "the interface font has Segoe UI only when its files exist");
      check(font->choices.back() == "Custom file\xE2\x80\xA6" && font->choice_values.back() == "custom" && font->reselect_value == "custom", "the last interface font choice is Custom file... and can be chosen again");
      check(font->default_value == (segoe ? "segoe" : "scp"), "the interface font default is the platform default");
      check((font->choice_values.front() == "segoe") == segoe, "Segoe UI is the first choice when offered");
      const size_t inter_index = segoe ? 1U : 0U;
      check(font->choice_values[inter_index] == "inter" && font->choices[inter_index] == "Inter" && font->choices[inter_index + 1] == "Source Code Pro" && font->choice_values[inter_index + 1] == "scp", "Inter and Source Code Pro are offered");

      check(dialog.control_rect(SettingId::InterfaceFont, static_cast<int>(inter_index), &rect), "the Inter choice is shown");
      click(dialog, rect);
      changes = dialog.take_changes();
      check(changes.size() == 1 && changes[0].key == "font" && changes[0].value == "inter" && !changes[0].reset, "clicking Inter gives font = inter");

      // Custom file: a click always gives a change, even when a custom file is the current value (to pick another file).
      SettingsSnapshot custom = defaults_snapshot();
      custom.set(SettingId::InterfaceFont, "custom");
      custom.set_hint(SettingId::InterfaceFont, "Used for all text: Noto.ttc");
      dialog.set_snapshot(custom);
      check(dialog.control_rect(SettingId::InterfaceFont, static_cast<int>(font->choices.size() - 1), &rect), "the Custom file choice is shown");
      click(dialog, rect);
      changes = dialog.take_changes();
      check(changes.size() == 1 && changes[0].key == "font" && changes[0].value == "custom", "clicking Custom file again still gives a change");
      check(dialog.control_rect(SettingId::InterfaceFont, static_cast<int>(inter_index), &rect), "the Inter choice is shown while custom is current");
      click(dialog, rect);
      changes = dialog.take_changes();
      check(changes.size() == 1 && changes[0].value == "inter", "leaving a custom file for Inter gives a change");
      dialog.set_snapshot(defaults_snapshot());
    }
  }

  // The icon choice.
  check(dialog.control_rect(SettingId::AppIcon, 2, &rect), "icon 2 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "app-icon" && changes[0].value == "pixels", "clicking the third icon gives app-icon = pixels");

  // Stepper: plus, minus, and the limits.
  check(dialog.control_rect(SettingId::UiScale, 2, &rect), "ui scale plus is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "ui-scale" && changes[0].value == "1.25", "plus on UI scale 1.00 gives 1.25");
  check(dialog.control_rect(SettingId::UiScale, 0, &rect), "ui scale minus is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].value == "0.75", "minus on UI scale 1.00 gives 0.75");
  {
    SettingsSnapshot at_max = defaults_snapshot();
    at_max.set(SettingId::UiScale, "3.00");
    dialog.set_snapshot(at_max);
    dialog.control_rect(SettingId::UiScale, 2, &rect);
    click(dialog, rect);
    check(dialog.take_changes().empty(), "plus at the maximum UI scale gives no change");
    SettingsSnapshot at_min = defaults_snapshot();
    at_min.set(SettingId::UiScale, "0.50");
    dialog.set_snapshot(at_min);
    dialog.control_rect(SettingId::UiScale, 0, &rect);
    click(dialog, rect);
    check(dialog.take_changes().empty(), "minus at the minimum UI scale gives no change");
    dialog.set_snapshot(defaults_snapshot());
  }

  // UI scale: Auto is the default, shown as an extra button after the stepper.
  {
    const SettingDescriptor* ui = find_setting_descriptor(SettingId::UiScale);
    check(ui != nullptr && ui->default_value == "auto" && ui->auto_button == "Auto" && ui->live, "UI scale defaults to auto and has an Auto button");
    SDL_Rect auto_rect{};
    SDL_Rect plus_rect{};
    check(dialog.control_rect(SettingId::UiScale, 3, &auto_rect) && dialog.control_rect(SettingId::UiScale, 2, &plus_rect), "the Auto button and the plus button are shown");
    check(auto_rect.x >= plus_rect.x + plus_rect.w && auto_rect.w > 0, "the Auto button sits after the stepper");
    click(dialog, auto_rect);
    check(dialog.take_changes().empty(), "Auto does nothing while the value is already automatic");

    SettingsSnapshot fixed = defaults_snapshot();
    fixed.set(SettingId::UiScale, "1.50");
    fixed.set_automatic(SettingId::UiScale, false);
    dialog.set_snapshot(fixed);
    dialog.control_rect(SettingId::UiScale, 3, &auto_rect);
    click(dialog, auto_rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].id == SettingId::UiScale && changes[0].key == "ui-scale" && changes[0].value == "auto" && !changes[0].reset, "Auto gives ui-scale = auto");

    // Pressing plus or minus while automatic switches to a fixed value stepped from the effective one.
    SettingsSnapshot automatic = defaults_snapshot();
    automatic.set(SettingId::UiScale, "1.50");
    dialog.set_snapshot(automatic);
    dialog.control_rect(SettingId::UiScale, 2, &plus_rect);
    click(dialog, plus_rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "ui-scale" && changes[0].value == "1.75", "plus while automatic at 1.50 gives the fixed value 1.75");
    dialog.control_rect(SettingId::UiScale, 0, &plus_rect);
    click(dialog, plus_rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].value == "1.25", "minus while automatic at 1.50 gives the fixed value 1.25");
    dialog.set_snapshot(defaults_snapshot());
  }

  // High DPI rendering: a Restart toggle, on by default on Windows, its key stored only when it differs from the default.
  {
    const SettingDescriptor* hd = find_setting_descriptor(SettingId::HighDpi);
    check(hd != nullptr && !hd->live && hd->key == "high-dpi" && hd->tab == SettingsTab::Display && hd->kind == SettingKind::Toggle, "High DPI rendering is a Restart toggle of the Display tab");
    check(hd != nullptr && hd->default_value == (display_scale::kHighDpiByDefault ? "on" : "off"), "High DPI rendering defaults to the platform default");
    SDL_Rect hd_rect{};
    check(dialog.control_rect(SettingId::HighDpi, 0, &hd_rect), "the High DPI switch is shown");
    click(dialog, hd_rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "high-dpi" && changes[0].value == (display_scale::kHighDpiByDefault ? "off" : "on") && !changes[0].reset, "clicking High DPI rendering flips it");
  }

  // Controls of other tabs are not hit while this tab is shown.
  check(!dialog.control_rect(SettingId::ToneMode, 0, &rect), "tone mode is not shown on the Display tab");

  // Tabs.
  click(dialog, dialog.tab_rect(SettingsTab::ToneColor));
  check(dialog.current_tab() == SettingsTab::ToneColor, "clicking a tab selects it");
  check(dialog.control_rect(SettingId::ToneMode, 1, &rect), "tone mode choice 1 is shown on the Tone tab");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "tone-map-mode" && changes[0].value == "bt2390", "clicking BT.2390 gives tone-map-mode = bt2390");

  check(dialog.control_rect(SettingId::Dither, 0, &rect), "dither toggle is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "dither" && changes[0].value == "off", "clicking the dither switch (on) gives dither = off");

  // The saved spellings of the tone settings are mobius, bt2390, off and tone-look.
  {
    const SettingDescriptor* tone = find_setting_descriptor(SettingId::ToneMode);
    const SettingDescriptor* look = find_setting_descriptor(SettingId::ToneLook);
    check(tone != nullptr && tone->choices.size() == 3 && tone->choices[0] == "Mobius" && tone->choice_values[0] == "mobius" && tone->default_value == "mobius", "tone mode choice 0 is Mobius (mobius)");
    check(look != nullptr && look->label == "Preview look" && look->hint == "Brightness, contrast and saturation tweak" && look->key == "tone-look", "preview look label, hint and key");
  }

  check(dialog.control_rect(SettingId::ToneExposure, 2, &rect), "exposure plus is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "tone-exposure" && changes[0].value == "0.5", "plus on exposure 0.0 gives 0.5");

  // The wheel sensitivity never lands on 0.
  click(dialog, dialog.tab_rect(SettingsTab::Playback));
  {
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set(SettingId::WheelSensitivity, "0.1");
    dialog.set_snapshot(snapshot);
    check(dialog.control_rect(SettingId::WheelSensitivity, 0, &rect), "wheel sensitivity minus is shown");
    click(dialog, rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "wheel-sensitivity" && changes[0].value == "-0.1", "minus on wheel sensitivity 0.1 jumps over 0 to -0.1");
    snapshot.set(SettingId::WheelSensitivity, "-0.1");
    dialog.set_snapshot(snapshot);
    dialog.control_rect(SettingId::WheelSensitivity, 2, &rect);
    click(dialog, rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].value == "0.1", "plus on wheel sensitivity -0.1 jumps over 0 to 0.1");
    dialog.set_snapshot(defaults_snapshot());
  }
  check(dialog.control_rect(SettingId::AutoLoop, 2, &rect), "auto-loop choice 2 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "auto-loop-mode" && changes[0].value == "pp", "clicking Ping-pong gives auto-loop-mode = pp");
  // The loop playing now is a popover-only session control: the Playback tab does not show it.
  check(!dialog.control_rect(SettingId::LoopNow, 0, &rect), "the dialog has no Loop row (it is session state)");
  {
    const SettingDescriptor* auto_loop = find_setting_descriptor(SettingId::AutoLoop);
    check(auto_loop != nullptr && auto_loop->label == "Auto-loop at start" && auto_loop->hint == "Starts a loop once the buffer is full" && auto_loop->key == "auto-loop-mode" && auto_loop->choice_values.size() == 3,
          "the dialog option is Auto-loop at start with its key and three choices");
  }

  // Reset this tab: one reset change per setting of the tab, with the default value.
  click(dialog, dialog.reset_button_rect());
  changes = dialog.take_changes();
  int playback_settings = 0;
  for (const SettingDescriptor& d : settings_descriptors()) {
    playback_settings += (d.tab == SettingsTab::Playback && !d.session) ? 1 : 0;
  }
  check(static_cast<int>(changes.size()) == playback_settings && playback_settings == 5, "Reset this tab gives one change for each setting of the tab");
  bool all_reset = true;
  for (const SettingChange& c : changes) {
    const SettingDescriptor* d = find_setting_descriptor(c.id);
    all_reset = all_reset && c.reset && d != nullptr && c.value == d->default_value && c.key == d->key;
  }
  check(all_reset, "every reset change carries the key and the default value");
  check(dialog.is_open(), "Reset this tab leaves the dialog open");

  // A click on the overlay outside the dialog is swallowed and changes nothing.
  const SDL_Event outside = mouse_down(2, 2);
  check(dialog.handle_event(outside), "a click outside the dialog is consumed");
  check(dialog.take_changes().empty() && dialog.is_open(), "a click outside the dialog changes nothing");
  // A right click is consumed and changes nothing.
  dialog.control_rect(SettingId::SeekMode, 1, &rect);
  const SDL_Event right = mouse_down(rect.x + 2, rect.y + 2, SDL_BUTTON_RIGHT);
  check(dialog.handle_event(right) && dialog.take_changes().empty(), "a right click is consumed and changes nothing");
}

// The Restart settings: badge, keys, saved spellings, joined toggle buttons, greyed rows; and the About tab buttons.
void test_restart_settings_and_about() {
  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  dialog.open();
  dialog.set_snapshot(defaults_snapshot());

  // Descriptors: which settings are Restart, and their keys.
  struct Expected {
    SettingId id;
    const char* key;
    SettingsTab tab;
  };
  const Expected restart[] = {
      {SettingId::HighDpi, "high-dpi", SettingsTab::Display},
      {SettingId::WindowSizeAtStart, "window-size-at-start", SettingsTab::Display},
      {SettingId::StartFullscreen, "fullscreen", SettingsTab::Display},
      {SettingId::TenBpc, "10-bpc", SettingsTab::ToneColor},
      {SettingId::AutoCrop, "auto-crop", SettingsTab::Playback},
      {SettingId::FrameBufferSize, "frame-buffer-size", SettingsTab::Performance},
      {SettingId::FrameBufferOnDemand, "frame-buffer-on-demand", SettingsTab::Performance},
      {SettingId::HwAccel, "hwaccel", SettingsTab::Performance},
      {SettingId::HistogramWindow, "histogram-window", SettingsTab::Performance},
      {SettingId::VectorscopeWindow, "vectorscope-window", SettingsTab::Performance},
      {SettingId::WaveformWindow, "waveform-window", SettingsTab::Performance},
  };
  for (const Expected& e : restart) {
    const SettingDescriptor* d = find_setting_descriptor(e.id);
    check(d != nullptr && !d->live && d->key == e.key && d->tab == e.tab, std::string("restart setting ") + e.key + " is a Restart setting of the expected tab");
  }
  int restart_count = 0;
  for (const SettingDescriptor& d : settings_descriptors()) {
    restart_count += (!d.live && d.kind != SettingKind::Button) ? 1 : 0;
  }
  check(restart_count == 11, "eleven Restart settings");

  // The settings that are saved when the user changes them with a key, a chip or the transport bar: the preferences about how things are
  // viewed, with their keys of the settings file. The state of the comparison and the exposure are not saved.
  {
    struct Persisted {
      SettingId id;
      const char* key;
    };
    const Persisted persisted[] = {
        {SettingId::DisplayMode, "display-mode"},   {SettingId::TextureFiltering, "bilinear-texture"}, {SettingId::InputAlignment, "fast-alignment"},
        {SettingId::ToneMode, "tone-map-mode"},     {SettingId::ToneLook, "tone-look"},               {SettingId::Dither, "dither"},
        {SettingId::TenBpc, "10-bpc"},              {SettingId::SeekMode, "seek-mode"},               {SettingId::SeekAccuracy, "seek-accuracy"},
    };
    int persisted_count = 0;
    for (const Persisted& p : persisted) {
      const SettingDescriptor* d = find_setting_descriptor(p.id);
      check(is_runtime_persisted_setting(p.id), std::string(p.key) + " is saved when changed at runtime");
      check(d != nullptr && d->key == p.key && !d->session && (d->kind == SettingKind::Choice || d->kind == SettingKind::Toggle), std::string(p.key) + " has a Choice or Toggle row with its key");
      bool default_is_a_value = d != nullptr && d->kind == SettingKind::Toggle ? (d->default_value == "on" || d->default_value == "off") : false;
      if (d != nullptr && d->kind == SettingKind::Choice) {
        default_is_a_value = std::find(d->choice_values.begin(), d->choice_values.end(), d->default_value) != d->choice_values.end();
      }
      check(default_is_a_value, std::string(p.key) + " has a default that is one of its values");
      ++persisted_count;
    }
    int flagged = 0;
    for (const SettingDescriptor& d : settings_descriptors()) {
      flagged += is_runtime_persisted_setting(d.id) ? 1 : 0;
    }
    check(flagged == persisted_count, "no other setting is saved at runtime");
    check(!is_runtime_persisted_setting(SettingId::ToneExposure) && !is_runtime_persisted_setting(SettingId::LoopNow) && !is_runtime_persisted_setting(SettingId::AutoLoop) && !is_runtime_persisted_setting(SettingId::TonePeakNits) &&
              !is_runtime_persisted_setting(SettingId::WindowSizeAtStart) && !is_runtime_persisted_setting(SettingId::AboutResetAll),
          "the exposure, the loop playing now, the other dialog-only settings and the buttons are not saved at runtime");
    const SettingDescriptor* window = find_setting_descriptor(SettingId::WindowSizeAtStart);
    check(window != nullptr && window->default_value == "last" && window->choices.size() == 3 && window->choices[2] == "Last size and position", "Window at start defaults to Last size and position");
  }

  SDL_Rect rect{};
  // Window at start: a choice (Default, Fit to display, Last size and position) with the Fullscreen toggle at the end of the same row.
  const char* const size_values[3] = {"default", "fit", "last"};
  SDL_Rect size_rects[3];
  for (int i = 0; i < 3; ++i) {
    check(dialog.control_rect(SettingId::WindowSizeAtStart, i, &size_rects[i]), "a window size choice is shown");
  }
  check(!dialog.control_rect(SettingId::WindowSizeAtStart, 3, &rect), "only three window size choices");
  check(size_rects[0].x < size_rects[1].x && size_rects[1].x < size_rects[2].x, "the window size choices are in order");
  // The snapshot says last (the default): clicking Default gives window-size-at-start = default, clicking Last size and position (current) gives nothing.
  click(dialog, size_rects[0]);
  std::vector<SettingChange> changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::WindowSizeAtStart && changes[0].key == "window-size-at-start" && changes[0].value == size_values[0] && !changes[0].reset, "clicking Default gives window-size-at-start = default");
  click(dialog, size_rects[2]);
  check(dialog.take_changes().empty(), "clicking the current window size choice changes nothing");
  click(dialog, size_rects[1]);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].value == size_values[1], "clicking Fit to display gives window-size-at-start = fit");
  {
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set(SettingId::WindowSizeAtStart, "default");
    dialog.set_snapshot(snapshot);
    click(dialog, size_rects[2]);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].value == "last", "clicking Last size and position gives window-size-at-start = last");
    dialog.set_snapshot(defaults_snapshot());
  }
  rect = size_rects[1];
  SDL_Rect fullscreen_rect{};
  check(dialog.control_rect(SettingId::StartFullscreen, 0, &fullscreen_rect) && fullscreen_rect.x > size_rects[2].x + size_rects[2].w && fullscreen_rect.y == size_rects[2].y, "the Fullscreen button follows the size choices on the same row, with a gap");
  click(dialog, fullscreen_rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "fullscreen" && changes[0].value == "on", "clicking Fullscreen gives fullscreen = on");
  {
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set(SettingId::StartFullscreen, "on");
    dialog.set_snapshot(snapshot);
    click(dialog, fullscreen_rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "fullscreen" && changes[0].value == "off", "clicking Fullscreen while it is on turns it off");
    dialog.set_snapshot(defaults_snapshot());
  }

  // Tone & color: 10 bits per component.
  dialog.select_tab(SettingsTab::ToneColor);
  check(dialog.control_rect(SettingId::TenBpc, 0, &rect), "the 10 bits switch is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "10-bpc" && changes[0].value == "on", "clicking the 10 bits switch gives 10-bpc = on");

  // Playback: automatic crop.
  dialog.select_tab(SettingsTab::Playback);
  check(dialog.control_rect(SettingId::AutoCrop, 1, &rect), "automatic crop choice 1 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "auto-crop" && changes[0].value == "dimension", "clicking Dimension gives auto-crop = dimension");
  check(dialog.control_rect(SettingId::AutoCrop, 0, &rect), "automatic crop choice 0 is shown");
  click(dialog, rect);
  check(dialog.take_changes().empty(), "clicking the current automatic crop choice (Auto, the default) gives no change");

  // Performance: frame buffer stepper, on-demand toggle, hardware decoding, scope windows.
  dialog.select_tab(SettingsTab::Performance);
  check(dialog.control_rect(SettingId::FrameBufferSize, 2, &rect), "frame buffer size plus is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "frame-buffer-size" && changes[0].value == "60", "plus on frame buffer size 50 gives 60");
  {
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set(SettingId::FrameBufferSize, "10");
    dialog.set_snapshot(snapshot);
    dialog.control_rect(SettingId::FrameBufferSize, 0, &rect);
    click(dialog, rect);
    check(dialog.take_changes().empty(), "minus at the minimum frame buffer size (10) gives no change");
    snapshot.set(SettingId::FrameBufferSize, "500");
    dialog.set_snapshot(snapshot);
    dialog.control_rect(SettingId::FrameBufferSize, 2, &rect);
    click(dialog, rect);
    check(dialog.take_changes().empty(), "plus at the maximum frame buffer size (500) gives no change");
    dialog.set_snapshot(defaults_snapshot());
  }
  check(dialog.control_rect(SettingId::FrameBufferOnDemand, 0, &rect), "the on-demand switch is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "frame-buffer-on-demand" && changes[0].value == "on", "clicking the on-demand switch gives frame-buffer-on-demand = on");
  check(dialog.control_rect(SettingId::HwAccel, 0, &rect), "hardware decoding choice 0 (None) is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "hwaccel" && changes[0].value == "none", "clicking None gives hwaccel = none");
  check(dialog.control_rect(SettingId::HwAccel, 2, &rect), "hardware decoding choice 2 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "hwaccel" && changes[0].value == "cuda", "clicking CUDA gives hwaccel = cuda");
  check(dialog.control_rect(SettingId::HwAccel, 3, &rect), "hardware decoding choice 3 is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "hwaccel" && changes[0].value == "d3d11va", "clicking D3D11VA gives hwaccel = d3d11va");
  check(dialog.control_rect(SettingId::HwAccel, 1, &rect), "hardware decoding choice 1 (Auto) is shown");
  click(dialog, rect);
  check(dialog.take_changes().empty(), "clicking the current hardware decoding choice (Auto, the default) gives no change");

  SDL_Rect histogram{};
  SDL_Rect vectorscope{};
  SDL_Rect waveform{};
  check(dialog.control_rect(SettingId::HistogramWindow, 0, &histogram) && dialog.control_rect(SettingId::VectorscopeWindow, 0, &vectorscope) && dialog.control_rect(SettingId::WaveformWindow, 0, &waveform), "the three scope buttons are shown");
  check(histogram.y == vectorscope.y && vectorscope.y == waveform.y && histogram.x < vectorscope.x && vectorscope.x < waveform.x, "the scope buttons share one row, in order");
  click(dialog, vectorscope);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "vectorscope-window" && changes[0].value == "on", "clicking Vectorscope gives vectorscope-window = on");
  {
    // Each of the three can be on at once.
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set(SettingId::HistogramWindow, "on");
    snapshot.set(SettingId::VectorscopeWindow, "on");
    snapshot.set(SettingId::WaveformWindow, "on");
    dialog.set_snapshot(snapshot);
    click(dialog, waveform);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "waveform-window" && changes[0].value == "off", "with the three scopes on, clicking Waveform turns only that one off");
    dialog.set_snapshot(defaults_snapshot());
  }

  // Reset this tab includes the Restart settings of the tab (the three scope buttons are three settings).
  click(dialog, dialog.reset_button_rect());
  changes = dialog.take_changes();
  int performance_settings = 0;
  for (const SettingDescriptor& d : settings_descriptors()) {
    performance_settings += d.tab == SettingsTab::Performance && d.kind != SettingKind::Button ? 1 : 0;  // the decoder status row is not a setting
  }
  check(performance_settings == 7 && static_cast<int>(changes.size()) == performance_settings, "Reset this tab on Performance gives one reset for each of its 7 settings");
  bool has_hwaccel_reset = false;
  for (const SettingChange& c : changes) {
    has_hwaccel_reset = has_hwaccel_reset || (c.key == "hwaccel" && c.reset && c.value == "auto");
  }
  check(has_hwaccel_reset, "Reset this tab resets the Restart settings with their defaults");

  // Auto-loop and the on-demand history exclude each other: a greyed row ignores clicks.
  {
    dialog.select_tab(SettingsTab::Playback);
    SettingsSnapshot snapshot = defaults_snapshot();
    snapshot.set_disabled(SettingId::AutoLoop, "Not available with 'Rebuild history on demand' (Performance tab)");
    dialog.set_snapshot(snapshot);
    check(dialog.control_rect(SettingId::AutoLoop, 1, &rect), "the greyed auto-loop row is still laid out");
    click(dialog, rect);
    check(dialog.take_changes().empty(), "a click on a greyed choice gives no change");
    dialog.set_snapshot(defaults_snapshot());
    click(dialog, rect);
    check(dialog.take_changes().size() == 1, "the same click gives a change when the row is not greyed");

    dialog.select_tab(SettingsTab::Performance);
    SettingsSnapshot other = defaults_snapshot();
    other.set_disabled(SettingId::FrameBufferOnDemand, "Not available while Auto-loop is on (Playback & seek tab)");
    dialog.set_snapshot(other);
    dialog.control_rect(SettingId::FrameBufferOnDemand, 0, &rect);
    click(dialog, rect);
    check(dialog.take_changes().empty(), "a click on a greyed switch gives no change");
    dialog.set_snapshot(defaults_snapshot());
  }

  // About tab.
  dialog.select_tab(SettingsTab::About);
  check(dialog.max_scroll() == 0, "the About tab fits");
  check(is_action_setting(SettingId::AboutCopyVersion) && is_action_setting(SettingId::AboutResetAll) && !is_action_setting(SettingId::AutoCrop), "the About buttons are actions");
  check(dialog.control_rect(SettingId::AboutCopyVersion, 0, &rect), "the Copy button is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::AboutCopyVersion && changes[0].key.empty() && !changes[0].reset, "Copy gives an action with no key");
  check(dialog.control_rect(SettingId::AboutExport, 0, &rect), "the Export button is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::AboutExport, "Export gives an action");
#ifdef _WIN32
  check(dialog.control_rect(SettingId::AboutSettingsFolder, 0, &rect), "the Open folder button is shown on Windows");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::AboutSettingsFolder, "Open folder gives an action");
#else
  check(!dialog.control_rect(SettingId::AboutSettingsFolder, 0, &rect), "there is no Open folder button outside Windows");
#endif

  // UPDATES rows: the toggle gives its key, Check now and Install give actions, an inactive copy has no buttons.
  {
    SettingsSnapshot snapshot = defaults_snapshot();
    add_available_update(snapshot);
    dialog.set_snapshot(snapshot);
    check(dialog.max_scroll() == 0, "the About tab still fits with an update waiting");
    check(is_action_setting(SettingId::AboutUpdateCheck) && is_action_setting(SettingId::AboutUpdateInstall) && !is_action_setting(SettingId::UpdateAuto), "the update buttons are actions, the automatic check is a switch");
    check(dialog.control_rect(SettingId::AboutUpdateCheck, 0, &rect), "the Check now button is shown");
    click(dialog, rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].id == SettingId::AboutUpdateCheck && changes[0].key.empty(), "Check now gives an action with no key");
    check(dialog.control_rect(SettingId::AboutUpdateInstall, 0, &rect), "the Install button is shown");
    click(dialog, rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].id == SettingId::AboutUpdateInstall && changes[0].key.empty(), "Install gives an action with no key");
    check(dialog.control_rect(SettingId::UpdateAuto, 0, &rect), "the automatic check switch is shown");
    click(dialog, rect);
    changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].id == SettingId::UpdateAuto && changes[0].key == "check-updates" && changes[0].value == "off", "the switch turns check-updates off");

    SettingsSnapshot idle = defaults_snapshot();
    snapshot = idle;
    snapshot.set_button(SettingId::AboutUpdateCheck, "Check now");
    snapshot.set_button(SettingId::AboutUpdateInstall, "");
    dialog.set_snapshot(snapshot);
    check(dialog.control_rect(SettingId::AboutUpdateCheck, 0, &rect), "Check now is shown with nothing to install");
    check(!dialog.control_rect(SettingId::AboutUpdateInstall, 0, &rect), "there is no Install button with nothing to install");

    SettingsSnapshot inactive = defaults_snapshot();
    add_inactive_update(inactive);
    dialog.set_snapshot(inactive);
    check(!dialog.control_rect(SettingId::AboutUpdateCheck, 0, &rect) && !dialog.control_rect(SettingId::AboutUpdateInstall, 0, &rect), "an inactive copy has no update buttons");
    if (dialog.control_rect(SettingId::UpdateAuto, 0, &rect)) {
      click(dialog, rect);
      check(dialog.take_changes().empty(), "the greyed automatic check ignores clicks");
    }
    dialog.set_snapshot(defaults_snapshot());
  }

  // Reset all needs a second click, right after the first; anything else in between cancels it.
  SDL_Rect reset_all{};
  check(dialog.control_rect(SettingId::AboutResetAll, 0, &reset_all), "the Reset all button is shown");
  click(dialog, reset_all);
  check(dialog.reset_all_armed() && dialog.take_changes().empty(), "the first click on Reset all only arms it");
  click(dialog, reset_all);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::AboutResetAll && !dialog.reset_all_armed(), "the second click gives the Reset all action");
  click(dialog, reset_all);
  click(dialog, rect);  // Export
  check(!dialog.reset_all_armed(), "a click elsewhere cancels the confirmation");
  dialog.take_changes();
  click(dialog, reset_all);
  check(dialog.reset_all_armed(), "Reset all can be armed again");
  dialog.select_tab(SettingsTab::Display);
  check(!dialog.reset_all_armed(), "changing tab cancels the confirmation");
  dialog.select_tab(SettingsTab::About);
  click(dialog, reset_all);
  dialog.close();
  dialog.open();
  check(!dialog.reset_all_armed(), "closing the dialog cancels the confirmation");

  // Reset this tab does nothing on the About tab.
  dialog.select_tab(SettingsTab::About);
  click(dialog, dialog.reset_button_rect());
  check(dialog.take_changes().empty(), "Reset this tab gives no change on the About tab");
}

// The Windows integration tab: status row, entry switches, placement, file type chips and the preview.
void test_windows_tab() {
  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  dialog.open();
  dialog.select_tab(SettingsTab::Windows);
  SDL_Rect rect{};
  SDL_Rect unregister_rect{};

#ifdef _WIN32
  // Not registered: only the Register button is shown.
  SettingsSnapshot snapshot = defaults_snapshot();
  dialog.set_snapshot(snapshot);
  check(dialog.max_scroll() == 0, "the Windows integration tab fits without scrolling");
  check(dialog.control_rect(SettingId::ExplorerRegister, 0, &rect), "the Register button is shown when not registered");
  check(!dialog.control_rect(SettingId::ExplorerUnregister, 0, &unregister_rect), "no Unregister button when not registered");
  click(dialog, rect);
  std::vector<SettingChange> changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerRegister && changes[0].key.empty() && !changes[0].reset, "Register gives an action with no key");
  check(is_action_setting(SettingId::ExplorerRegister) && is_action_setting(SettingId::ExplorerUnregister), "the registration buttons are actions");

  // Registered: Re-register and Unregister side by side.
  set_explorer_registration_snapshot(&snapshot, "registered", "");
  dialog.set_snapshot(snapshot);
  check(dialog.control_rect(SettingId::ExplorerRegister, 0, &rect) && dialog.control_rect(SettingId::ExplorerUnregister, 0, &unregister_rect), "both buttons are shown when registered");
  check(rect.x + rect.w < unregister_rect.x && rect.y == unregister_rect.y, "the two buttons sit side by side");
  click(dialog, unregister_rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerUnregister, "Unregister gives its own action");
  set_explorer_registration_snapshot(&snapshot, "other", "D:/Some folder/with a long name/video-compare/video-compare-shell.exe");
  dialog.set_snapshot(snapshot);
  check(dialog.max_scroll() == 0, "the tab fits with the path of another copy");

  // Entry switches, placement and file type chips: changes without a key (lists) and the placement key.
  check(dialog.control_rect(SettingId::ExplorerEntryCompare, 0, &rect), "the Compare selected videos switch is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerEntryCompare && changes[0].key.empty() && changes[0].value == "off" && !changes[0].reset, "clicking the Compare switch (on) gives off");
  check(is_explorer_list_setting(SettingId::ExplorerEntryCompare) && is_explorer_list_setting(SettingId::ExplorerExtY4m) && !is_explorer_list_setting(SettingId::ExplorerPlacement) && !is_explorer_list_setting(SettingId::DisplayMode), "which settings are stored as lists");
  snapshot.set(SettingId::ExplorerEntryLeftRef, "off");
  dialog.set_snapshot(snapshot);
  check(dialog.control_rect(SettingId::ExplorerEntryLeftRef, 0, &rect), "the left reference switch is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerEntryLeftRef && changes[0].value == "on", "clicking the left reference switch (off) gives on");

  // The controls sit next to their labels, in one column, not at the right edge of the tab.
  {
    SDL_Rect compare_rect{};
    SDL_Rect left_rect{};
    SDL_Rect with_rect{};
    SDL_Rect placement_rect{};
    SDL_Rect mkv_rect{};
    check(dialog.control_rect(SettingId::ExplorerEntryCompare, 0, &compare_rect) && dialog.control_rect(SettingId::ExplorerEntryLeftRef, 0, &left_rect) && dialog.control_rect(SettingId::ExplorerEntryCompareWith, 0, &with_rect) &&
              dialog.control_rect(SettingId::ExplorerPlacement, 0, &placement_rect) && dialog.control_rect(SettingId::ExplorerExtMkv, 0, &mkv_rect),
          "the controls of the Windows integration tab are shown");
    check(compare_rect.x == left_rect.x && left_rect.x == with_rect.x && placement_rect.x == with_rect.x && mkv_rect.x == with_rect.x, "the switches, the placement and the file types start in one column");
    const SDL_Rect content = dialog.content_rect();
    check(with_rect.x - content.x < content.w / 2, "the entry switches sit in the left half of the tab, next to their labels");
    check(with_rect.x + with_rect.w + 8 < content.x + content.w - content.w / 4, "there is room for the menu preview right of the switches");
  }

  check(dialog.control_rect(SettingId::ExplorerPlacement, 0, &rect), "Top level is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].key == "explorer-placement" && changes[0].value == "top", "clicking Top level gives explorer-placement = top");
  check(dialog.control_rect(SettingId::ExplorerPlacement, 1, &rect), "the submenu choice is shown");

  check(dialog.control_rect(SettingId::ExplorerExtMkv, 0, &rect), "the .mkv chip is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerExtMkv && changes[0].value == "off", "clicking the .mkv chip (on) gives off");
  check(dialog.control_rect(SettingId::ExplorerExtY4m, 0, &rect), "the .y4m chip is shown");
  click(dialog, rect);
  changes = dialog.take_changes();
  check(changes.size() == 1 && changes[0].id == SettingId::ExplorerExtY4m && changes[0].value == "on", "clicking the .y4m chip (off) gives on");
  for (int i = 0; i < 10; ++i) {
    check(dialog.control_rect(static_cast<SettingId>(static_cast<int>(SettingId::ExplorerExtMkv) + i), 0, &rect), "every file type chip is shown (" + std::to_string(i) + ")");
  }

  // Reset this tab: one reset for each of the 3 entries, the placement and the 10 file types; the buttons are not settings.
  click(dialog, dialog.reset_button_rect());
  changes = dialog.take_changes();
  check(changes.size() == 14, "Reset this tab on Windows integration gives 14 resets (got " + std::to_string(changes.size()) + ")");
  bool all_reset = true;
  bool placement_reset = false;
  for (const SettingChange& c : changes) {
    all_reset = all_reset && c.reset;
    placement_reset = placement_reset || (c.id == SettingId::ExplorerPlacement && c.key == "explorer-placement" && c.value == "submenu");
  }
  check(all_reset && placement_reset, "the resets carry the default values");

  // The Explorer entries have no Live or Restart badge.
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (d.tab == SettingsTab::Windows) {
      check(d.no_badge, "no badge on the Windows integration tab");
    }
  }
#else
  dialog.set_snapshot(defaults_snapshot());
  check(!dialog.control_rect(SettingId::ExplorerRegister, 0, &rect), "no Explorer controls outside Windows");
  check(dialog.max_scroll() == 0, "the note fits");
#endif
}

void test_closing() {
  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_snapshot(defaults_snapshot());

  const SDL_Event escape = key_down(SDLK_ESCAPE);
  check(!dialog.handle_event(escape), "a closed dialog consumes nothing");
  check(!dialog.handle_event(mouse_down(10, 10)), "a closed dialog consumes no click");

  dialog.open();
  check(dialog.is_open(), "open() opens");
  check(dialog.handle_event(escape) && !dialog.is_open(), "Escape closes the dialog and is consumed");

  dialog.open();
  check(dialog.handle_event(key_down(SDLK_a)), "other key presses are consumed while open");
  check(!dialog.handle_event(key_up(SDLK_x)), "key releases are not consumed");
  check(!dialog.handle_event(mouse_up(100, 100)), "button releases are not consumed");
  check(dialog.handle_event(mouse_move(100, 100)), "mouse motion is consumed");
  check(dialog.handle_event(wheel(1)), "the wheel is consumed even without overflow");

  click(dialog, dialog.close_cross_rect());
  check(!dialog.is_open(), "the close cross closes the dialog");
  dialog.open();
  click(dialog, dialog.close_button_rect());
  check(!dialog.is_open(), "the Close button closes the dialog");

  // The window and quit events are not the dialog's business.
  dialog.open();
  SDL_Event quit;
  SDL_zero(quit);
  quit.type = SDL_QUIT;
  check(!dialog.handle_event(quit), "quit events are not consumed");
  SDL_Event window_event;
  SDL_zero(window_event);
  window_event.type = SDL_WINDOWEVENT;
  check(!dialog.handle_event(window_event), "window events are not consumed");
}

void test_scrolling() {
  {
    Canvas canvas(1280, 720);
    SettingsDialog dialog(canvas.renderer, bundled_font());
    dialog.set_scale(1.0F);
    dialog.open();
    dialog.set_snapshot(defaults_snapshot());
    for (int i = 0; i < SETTINGS_TAB_COUNT; ++i) {
      dialog.select_tab(static_cast<SettingsTab>(i));
      check(dialog.max_scroll() == 0, std::string("no overflow on tab ") + settings_tab_title(static_cast<SettingsTab>(i)) + " in a 1280 x 720 window at scale 1");
      dialog.handle_event(wheel(-3));
      check(dialog.scroll_offset() == 0, "the wheel does not scroll without overflow");
    }
  }
  {
    // A very short window: the dialog cannot shrink below half scale, so the Tone & color tab (five rows) overflows.
    Canvas canvas(900, 220);
    SettingsDialog dialog(canvas.renderer, bundled_font());
    dialog.set_scale(1.0F);
    dialog.open();
    dialog.set_snapshot(defaults_snapshot());
    dialog.select_tab(SettingsTab::ToneColor);
    const SDL_Rect box = dialog.dialog_rect();
    check(box.x >= 24 && box.y >= 24 && box.x + box.w <= 900 - 24 && box.y + box.h <= 220 - 24, "the dialog keeps a 24 pixel margin in a small window");
    const int max_scroll = dialog.max_scroll();
    check(max_scroll > 0, "the content overflows in a short window");
    check(dialog.scroll_offset() == 0, "the dialog starts at the top");
    SDL_Rect rect{};
    check(!dialog.control_rect(SettingId::Dither, 0, &rect), "a row below the content area is not hit-testable");
    dialog.handle_event(wheel(-1));
    check(dialog.scroll_offset() > 0, "wheel down scrolls");
    dialog.handle_event(wheel(1));
    check(dialog.scroll_offset() == 0, "wheel up scrolls back");
    dialog.handle_event(wheel(1));
    check(dialog.scroll_offset() == 0, "the scroll position does not go above the top");
    for (int i = 0; i < 20; ++i) {
      dialog.handle_event(wheel(-1));
    }
    check(dialog.scroll_offset() == max_scroll, "the scroll position stops at the end of the content");
    check(dialog.control_rect(SettingId::Dither, 0, &rect), "after scrolling down the last row is hit-testable");
    click(dialog, rect);
    const std::vector<SettingChange> changes = dialog.take_changes();
    check(changes.size() == 1 && changes[0].key == "dither", "a click on a scrolled row reaches the right setting");
    dialog.handle_event(key_down(SDLK_HOME));
    check(dialog.scroll_offset() == 0, "Home scrolls to the top");
    dialog.handle_event(key_down(SDLK_END));
    check(dialog.scroll_offset() == max_scroll, "End scrolls to the bottom");
    dialog.select_tab(SettingsTab::Display);
    check(dialog.scroll_offset() == 0, "changing tab goes back to the top");
  }
}


struct FontCase {
  const char* name;
  FontSelection selection;
};

// ---- Quick settings popover ----

// The gear button as Display lays it out: square, at the right end of the first button row of the transport bar.
SDL_Rect gear_anchor(const int w, const int h, const float scale) {
  const int margin_x = std::max(10, static_cast<int>(std::lround(12.0F * scale)));
  const int button_h = std::max(24, static_cast<int>(std::lround(27.0F * scale)));
  const int panel_h = std::max(56, static_cast<int>(std::lround(92.0F * scale)));
  const int button_y = h - panel_h + std::max(30, static_cast<int>(std::lround(34.0F * scale)));
  return SDL_Rect{w - margin_x - button_h, button_y, button_h, button_h};
}

// The video, a transport bar of the size Display gives it, and the gear button on it.
void paint_player_background(Canvas& canvas, const float scale) {
  paint_background(canvas);
  const int panel_h = std::max(56, static_cast<int>(std::lround(92.0F * scale)));
  SDL_SetRenderDrawColor(canvas.renderer, 24, 28, 31, 255);
  const SDL_Rect bar{0, canvas.h - panel_h, canvas.w, panel_h};
  SDL_RenderFillRect(canvas.renderer, &bar);
  const SDL_Rect gear = gear_anchor(canvas.w, canvas.h, scale);
  draw_gear_icon(canvas.renderer, gear.x + gear.w / 2, gear.y + gear.h / 2, gear.h / 3, SDL_Color{242, 182, 90, 255});
}

SettingsSnapshot popover_snapshot(const bool varied) {
  SettingsSnapshot snapshot = varied ? varied_snapshot() : defaults_snapshot();
  if (!varied) {
    snapshot.disabled.clear();
  }
  return snapshot;
}

bool rect_inside(const SDL_Rect& inner, const SDL_Rect& outer) {
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
}

void test_popover_behaviour() {
  Canvas canvas(1280, 720);
  const SDL_Rect gear = gear_anchor(1280, 720, 1.0F);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  dialog.set_snapshot(popover_snapshot(false));
  check(!dialog.is_popover_open() && !dialog.wants_events(), "the popover starts closed and wants no events");
  check(dialog.open_popover(gear), "the popover opens at 1280x720");
  check(dialog.is_popover_open() && !dialog.is_open() && dialog.wants_events(), "the popover is open, the dialog is not");
  const SDL_Rect pop = dialog.popover_rect();
  check(pop.w == 400 && pop.x >= 8 && pop.x + pop.w <= 1280 - 8 && pop.y >= 8 && pop.y + pop.h < gear.y, "the popover is 400 wide, inside the window and above the gear");

  // Every row of the spec has its controls inside the popover.
  struct Probe {
    SettingId id;
    int index;
  };
  const Probe probes[] = {{SettingId::ToneMode, 0},        {SettingId::ToneMode, 1},     {SettingId::ToneMode, 2},    {SettingId::ToneExposure, 0}, {SettingId::ToneExposure, 2},
                          {SettingId::Dither, 0},          {SettingId::TextureFiltering, 0}, {SettingId::TextureFiltering, 1}, {SettingId::DisplayMode, 0}, {SettingId::DisplayMode, 1},
                          {SettingId::DisplayMode, 2},     {SettingId::SeekAccuracy, 0}, {SettingId::SeekAccuracy, 1}, {SettingId::SeekAccuracy, 2},   {SettingId::LoopNow, 0},
                          {SettingId::LoopNow, 1},         {SettingId::LoopNow, 2},      {SettingId::LoopNow, 3},       {SettingId::ExplorerRegister, 0}};
  for (const Probe& probe : probes) {
    SDL_Rect r{};
    check(dialog.control_rect(probe.id, probe.index, &r) && rect_inside(r, pop), "popover control " + std::to_string(static_cast<int>(probe.id)) + "/" + std::to_string(probe.index) + " is inside the popover");
  }
  SDL_Rect none{};
  check(!dialog.control_rect(SettingId::WheelSensitivity, 0, &none) && !dialog.control_rect(SettingId::SeekMode, 0, &none), "settings that are not in the popover have no control in it");
  // The NAVIGATION row is the loop playing now (Off, Forward, Backward, Ping-pong), not the start-up Auto-loop option.
  check(!dialog.control_rect(SettingId::AutoLoop, 0, &none), "the popover has no Auto-loop row");
  check(!dialog.control_rect(SettingId::LoopNow, 4, &none), "the Loop row has four choices");
  {
    const SettingDescriptor* loop = find_setting_descriptor(SettingId::LoopNow);
    check(loop != nullptr && loop->session && loop->key.empty() && loop->no_badge && loop->choices.size() == 4 && loop->choices[0] == "Off" && loop->choices[1] == "Forward" && loop->choices[2] == "Backward" &&
              loop->choices[3] == "Ping-pong" && loop->choice_values[1] == "fw" && loop->choice_values[2] == "bw" && loop->choice_values[3] == "pp",
          "the Loop descriptor is a keyless session choice: Off, Forward, Backward, Ping-pong in the order of the button cycle");
    check(is_session_setting(SettingId::LoopNow) && !is_session_setting(SettingId::AutoLoop), "only Loop is a session setting");
  }

  // Each click gives the same SettingChange as in the dialog.
  auto click_control = [&](SettingId id, int index) {
    SDL_Rect r{};
    check(dialog.control_rect(id, index, &r), "control to click exists");
    const SDL_Event e = mouse_down(r.x + r.w / 2, r.y + r.h / 2);
    check(dialog.handle_event(e), "a click on a control is consumed");
    dialog.handle_event(mouse_up(r.x + r.w / 2, r.y + r.h / 2));
  };
  click_control(SettingId::ToneMode, 1);
  click_control(SettingId::ToneMode, 2);
  click_control(SettingId::ToneExposure, 2);
  click_control(SettingId::Dither, 0);
  click_control(SettingId::TextureFiltering, 1);
  click_control(SettingId::DisplayMode, 2);
  click_control(SettingId::SeekAccuracy, 2);
  click_control(SettingId::LoopNow, 3);
  std::vector<SettingChange> changes = dialog.take_changes();
  check(changes.size() == 8, "eight clicks give eight changes");
  if (changes.size() == 8) {
    check(changes[0].key == "tone-map-mode" && changes[0].value == "bt2390", "Tone BT.2390");
    check(changes[1].key == "tone-map-mode" && changes[1].value == "off", "Tone Off");
    check(changes[2].key == "tone-exposure" && changes[2].value == "0.5", "Exposure + steps by 0.5 EV");
    check(changes[3].key == "dither" && changes[3].value == "off", "dither toggles off (it is on by default)");
    check(changes[4].key == "bilinear-texture" && changes[4].value == "on", "Texture Bilinear");
    check(changes[5].key == "display-mode" && changes[5].value == "hstack", "Layout H-stack");
    check(changes[6].key == "seek-accuracy" && changes[6].value == "exact", "Seek accuracy Exact");
    check(changes[7].id == SettingId::LoopNow && changes[7].key.empty() && changes[7].value == "pp" && !changes[7].reset, "Loop Ping-pong gives a session change with no key");
  }
  // The row follows the snapshot: the current state gives no change, the others do (each state, in every direction).
  {
    const char* const values[4] = {"off", "fw", "bw", "pp"};
    for (int current = 0; current < 4; ++current) {
      SettingsSnapshot snapshot = popover_snapshot(false);
      snapshot.set(SettingId::LoopNow, values[current]);
      snapshot.set_disabled(SettingId::AutoLoop, "Not available with 'Rebuild history on demand' (Performance tab)");  // does not grey the Loop row
      dialog.set_snapshot(snapshot);
      for (int target = 0; target < 4; ++target) {
        click_control(SettingId::LoopNow, target);
        const std::vector<SettingChange> loop_changes = dialog.take_changes();
        if (target == current) {
          check(loop_changes.empty(), std::string("clicking the current loop state (") + values[current] + ") changes nothing");
        } else {
          check(loop_changes.size() == 1 && loop_changes[0].id == SettingId::LoopNow && loop_changes[0].value == values[target], std::string("Loop ") + values[current] + " -> " + values[target]);
        }
      }
    }
    dialog.set_snapshot(popover_snapshot(false));
  }
  check(dialog.is_popover_open(), "clicks on the controls keep the popover open");

  // Mouse motion, wheel and release are consumed over the popover only.
  check(dialog.handle_event(mouse_move(pop.x + 20, pop.y + 20)), "motion over the popover is consumed");
  check(!dialog.handle_event(mouse_move(20, 20)), "motion elsewhere reaches the video");
  check(!dialog.handle_event(wheel(1)), "the wheel elsewhere reaches the video");
  dialog.handle_event(mouse_move(pop.x + 20, pop.y + 20));
  check(dialog.handle_event(wheel(1)), "the wheel over the popover is consumed");
  check(dialog.is_popover_open(), "motion and the wheel keep it open");
  // Keys other than Escape pass through.
  check(!dialog.handle_event(key_down(SDLK_t)) && !dialog.handle_event(key_down(SDLK_g)) && !dialog.handle_event(key_down(SDLK_SPACE)), "other keys reach the player");
  check(dialog.is_popover_open(), "other keys keep it open");

  // A click on the header or between rows does nothing but is consumed.
  check(dialog.handle_event(mouse_down(pop.x + 30, pop.y + 10)) && dialog.take_changes().empty() && dialog.is_popover_open(), "a click on the title is swallowed");
  dialog.handle_event(mouse_up(pop.x + 30, pop.y + 10));

  // Escape closes it.
  check(dialog.handle_event(key_down(SDLK_ESCAPE)) && !dialog.is_popover_open() && !dialog.wants_events(), "Escape closes the popover");

  // A left click outside closes it, is consumed, and so is the release; the next press is a normal one.
  dialog.open_popover(gear);
  check(dialog.handle_event(mouse_down(100, 100)), "a left click outside is consumed");
  check(!dialog.is_popover_open() && dialog.wants_events(), "the popover closed, its release is still wanted");
  check(dialog.handle_event(mouse_up(100, 100)), "the release of the closing click is consumed");
  check(!dialog.wants_events() && !dialog.handle_event(mouse_up(100, 100)), "later releases pass through");
  // A lost release never eats the release of a later press.
  dialog.open_popover(gear);
  dialog.handle_event(mouse_down(100, 100));
  check(!dialog.handle_event(mouse_down(200, 200)), "a new press is not consumed once closed");
  check(!dialog.handle_event(mouse_up(200, 200)) && !dialog.wants_events(), "and its release is not either");

  // A right click outside closes it and passes through.
  dialog.open_popover(gear);
  check(!dialog.handle_event(mouse_down(100, 100, SDL_BUTTON_RIGHT)) && !dialog.is_popover_open() && !dialog.wants_events(), "a right click outside closes it and reaches the video");

  // A click on the gear while it is open closes it (the click is consumed, so the gear button does not reopen it).
  dialog.open_popover(gear);
  check(dialog.handle_event(mouse_down(gear.x + gear.w / 2, gear.y + gear.h / 2)) && !dialog.is_popover_open(), "a click on the gear closes the popover and is consumed");
  dialog.handle_event(mouse_up(gear.x + gear.w / 2, gear.y + gear.h / 2));

  // "All settings..."
  dialog.open_popover(gear);
  const SDL_Rect link = dialog.popover_link_rect();
  check(rect_inside(link, dialog.popover_rect()), "the link is inside the popover");
  dialog.handle_event(mouse_down(link.x + link.w / 2, link.y + link.h / 2));
  check(!dialog.is_popover_open() && dialog.take_all_settings_request() && !dialog.take_all_settings_request(), "All settings... closes the popover and asks for the dialog once");
  dialog.handle_event(mouse_up(link.x + link.w / 2, link.y + link.h / 2));

  // The dialog and the popover exclude each other.
  dialog.open_popover(gear);
  dialog.open();
  check(dialog.is_open() && !dialog.is_popover_open(), "opening the dialog closes the popover");
  check(dialog.dialog_rect().w > 400 && dialog.handle_event(mouse_move(5, 5)), "the dialog is modal again");
  dialog.close();
  check(dialog.open_popover(gear) && !dialog.is_open(), "opening the popover closes the dialog");
  dialog.close_popover();

  // The popover does not dim the video: a pixel far from it keeps its colour.
  {
    paint_player_background(canvas, 1.0F);
    Uint32 before = 0;
    Uint32 after = 0;
    const SDL_Rect probe{40, 60, 1, 1};
    SDL_RenderReadPixels(canvas.renderer, &probe, SDL_PIXELFORMAT_ARGB8888, &before, 4);
    dialog.set_snapshot(popover_snapshot(false));
    dialog.open_popover(gear);
    dialog.render(popover_snapshot(false));
    SDL_RenderReadPixels(canvas.renderer, &probe, SDL_PIXELFORMAT_ARGB8888, &after, 4);
    check(before == after, "the popover does not dim the video");
    dialog.close_popover();
  }

  // Too small a window: the popover refuses to open (the caller opens the dialog), and it stays closed.
  {
    Canvas tiny(320, 240);
    SettingsDialog small(tiny.renderer, bundled_font());
    small.set_scale(1.0F);
    small.set_snapshot(popover_snapshot(false));
    check(!small.open_popover(gear_anchor(320, 240, 1.0F)) && !small.is_popover_open() && !small.wants_events(), "a 320x240 window gets no popover");
    check(!small.handle_event(mouse_down(10, 10)), "a refused popover takes no events");
  }
}

// The Explorer footer: texts, buttons and the action changes (never the registry: Display does that, and it is not in this test).
void test_popover_footer() {
  Canvas canvas(1280, 720);
  const SDL_Rect gear = gear_anchor(1280, 720, 1.0F);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);

  struct Case {
    const char* state;
    bool register_shown;
    bool unregister_shown;
    SettingId click;
  };
  const Case cases[] = {{"none", true, false, SettingId::ExplorerRegister}, {"registered", false, true, SettingId::ExplorerUnregister}, {"other", true, true, SettingId::ExplorerRegister}};
  for (const Case& c : cases) {
    SettingsSnapshot snapshot = defaults_snapshot();
    set_explorer_registration_snapshot(&snapshot, c.state, "D:/Other/video-compare-shell.exe");
    dialog.set_snapshot(snapshot);
    check(dialog.open_popover(gear), std::string("opens with the Explorer state ") + c.state);
    SDL_Rect reg{};
    SDL_Rect unreg{};
    check(dialog.control_rect(SettingId::ExplorerRegister, 0, &reg) == c.register_shown, std::string("Register button shown: ") + c.state);
    check(dialog.control_rect(SettingId::ExplorerUnregister, 0, &unreg) == c.unregister_shown, std::string("Unregister button shown: ") + c.state);
    SDL_Rect target = c.click == SettingId::ExplorerRegister ? reg : unreg;
    if (target.w > 0) {
      dialog.handle_event(mouse_down(target.x + target.w / 2, target.y + target.h / 2));
      const std::vector<SettingChange> changes = dialog.take_changes();
      check(changes.size() == 1 && changes[0].id == c.click && changes[0].key.empty() && changes[0].value.empty(), std::string("the button gives an action change: ") + c.state);
      check(dialog.is_popover_open(), "the footer buttons keep the popover open");
      dialog.handle_event(mouse_up(target.x, target.y));
    }
    // The footer is inside the popover and below the last row.
    check(rect_inside(reg.w > 0 ? reg : unreg, dialog.popover_rect()), "footer buttons inside the popover");
    dialog.close_popover();
  }
}

// A greyed popover row (any row the snapshot disables) shows the reason under it; a click on it does nothing.
void test_popover_greyed_row() {
  Canvas canvas(1280, 720);
  const SDL_Rect gear = gear_anchor(1280, 720, 1.0F);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  SettingsSnapshot plain = defaults_snapshot();
  dialog.set_snapshot(plain);
  dialog.open_popover(gear);
  const int plain_h = dialog.popover_rect().h;
  dialog.close_popover();

  SettingsSnapshot greyed = defaults_snapshot();
  greyed.set_disabled(SettingId::SeekAccuracy, "Not available with 'Rebuild history on demand' (Performance tab)");
  dialog.set_snapshot(greyed);
  check(dialog.open_popover(gear), "the popover opens with a greyed row");
  check(dialog.popover_rect().h > plain_h, "the reason makes the popover taller");
  SDL_Rect r{};
  check(dialog.control_rect(SettingId::SeekAccuracy, 1, &r), "the greyed row keeps its controls");
  dialog.handle_event(mouse_down(r.x + r.w / 2, r.y + r.h / 2));
  check(dialog.take_changes().empty(), "a click on a greyed row changes nothing");
  check(dialog.is_popover_open(), "and keeps the popover open");
}

struct PopoverConfig {
  const char* name;
  int w;
  int h;
  float scale;
};

// Draws the popover in every window and scale of the brief, with the three interface fonts; PNGs when png_dir is given.
void test_popover_rendering(const std::string& png_dir) {
  const PopoverConfig configs[] = {
      {"1024x600_ui1.0", 1024, 600, 1.0F},
      {"1024x600_ui2.0", 1024, 600, 2.0F},
      {"1280x720_ui1.0", 1280, 720, 1.0F},
      {"1920x1080_ui2.0", 1920, 1080, 2.0F},
  };
  std::vector<FontCase> fonts = {
      {"scp", FontSelection{FontMode::SourceCodePro, {}}},
      {"inter", FontSelection{FontMode::Inter, {}}},
  };
  if (segoe_ui_available()) {
    fonts.insert(fonts.begin(), FontCase{"segoe", FontSelection{FontMode::SegoeUI, {}}});
  }
  for (const FontCase& font_case : fonts) {
    for (const PopoverConfig& config : configs) {
      const std::string label = std::string(font_case.name) + " " + config.name;
      Canvas canvas(config.w, config.h);
      SettingsDialog dialog(canvas.renderer, font_case.selection);
      dialog.set_scale(config.scale);
      const SDL_Rect gear = gear_anchor(config.w, config.h, config.scale);
      // Looks: varied values (loop Ping-pong), defaults with no Explorer menu, registered, and registered for another copy.
      for (int look = 0; look < 4; ++look) {
        SettingsSnapshot snapshot = look == 0 ? varied_snapshot() : defaults_snapshot();
        if (look == 2) {
          set_explorer_registration_snapshot(&snapshot, "registered", "");
        } else if (look == 3) {
          set_explorer_registration_snapshot(&snapshot, "other", "D:/Some folder/with a long name/video-compare/video-compare-shell.exe");
          snapshot.set(SettingId::ToneMode, "off");
        }
        const char* const loop_values[4] = {"pp", "fw", "bw", "off"};
        snapshot.set(SettingId::LoopNow, loop_values[look]);
        dialog.set_snapshot(snapshot);
        check(dialog.open_popover(gear), "the popover opens: " + label);
        paint_player_background(canvas, config.scale);
        dialog.render(snapshot);
        const SDL_Rect pop = dialog.popover_rect();
        check(pop.x >= 8 && pop.y >= 8 && pop.x + pop.w <= config.w - 8 && pop.y + pop.h <= gear.y, "the popover is inside the window and above the gear: " + label);
        check(dialog.effective_scale() >= 0.7F, "the popover scale stays readable: " + label);
        check(pop.w == static_cast<int>(std::lround(400 * dialog.effective_scale())), "the popover is 400 logical pixels wide: " + label);
        // The controls of every row sit right of the label area and inside the panel.
        for (const SettingId id : {SettingId::ToneMode, SettingId::ToneExposure, SettingId::Dither, SettingId::TextureFiltering, SettingId::DisplayMode, SettingId::SeekAccuracy, SettingId::LoopNow}) {
          SDL_Rect r{};
          check(dialog.control_rect(id, 0, &r) && rect_inside(r, pop), "row control inside: " + label);
        }
        if (!png_dir.empty()) {
          const char* look_names[4] = {"varied", "defaults", "registered", "other"};
          check(write_png(canvas, png_dir + "/popover_" + font_case.name + "_" + config.name + "_" + look_names[look] + ".png"), "write popover png");
        }
        dialog.close_popover();
      }
    }
  }
}

struct Config {
  const char* name;
  int w;
  int h;
  float scale;
};

// Renders every tab with one interface font. The picture names start with the font name.
void render_with_font(const FontCase& font_case, const std::string& png_dir) {
  const Config configs[] = {
      {"1280x720_ui1.0", 1280, 720, 1.0F},
      {"1920x1080_ui2.0", 1920, 1080, 2.0F},
      {"1024x600_ui1.0", 1024, 600, 1.0F},
      {"1024x600_ui2.0", 1024, 600, 2.0F},
  };
  const char* tab_names[SETTINGS_TAB_COUNT] = {"display", "tone", "playback", "performance", "windows", "about"};

  for (const Config& config : configs) {
    const std::string label = std::string(font_case.name) + " " + config.name;
    Canvas canvas(config.w, config.h);
    check(canvas.renderer != nullptr, "software renderer");
    if (canvas.renderer == nullptr) {
      continue;
    }
    SettingsDialog dialog(canvas.renderer, font_case.selection);
    dialog.set_scale(config.scale);
    dialog.open();
    for (int variant = 0; variant < 2; ++variant) {
      const SettingsSnapshot snapshot = variant == 0 ? varied_snapshot() : defaults_snapshot();
      for (int t = 0; t < SETTINGS_TAB_COUNT; ++t) {
        dialog.select_tab(static_cast<SettingsTab>(t));
        paint_background(canvas);
        dialog.render(snapshot);

        const SDL_Rect box = dialog.dialog_rect();
        check(box.x >= 24 && box.y >= 24 && box.x + box.w <= config.w - 24 && box.y + box.h <= config.h - 24, "dialog inside the window margin: " + label);
        check(dialog.max_scroll() == 0 || config.h < 700, "the tab fits without scrolling: " + label + " " + tab_names[t]);

        // The panel colour (#20252b) is drawn at the dialog centre-left padding of an empty spot: sample just inside the dialog corner.
        Uint32 pixel = 0;
        SDL_Rect one{box.x + box.w - 6, box.y + box.h / 2, 1, 1};
        SDL_RenderReadPixels(canvas.renderer, &one, SDL_PIXELFORMAT_ARGB8888, &pixel, 4);
        check((pixel & 0x00FFFFFF) == 0x20252b || dialog.max_scroll() > 0, "panel colour at the right edge: " + label);

        if (!png_dir.empty() && variant == 0) {
          const std::string path = png_dir + "/" + font_case.name + "_" + config.name + "_" + std::to_string(t + 1) + "_" + tab_names[t] + ".png";
          check(write_png(canvas, path), "write " + path);
        }
        // scrolled to the end, when there is something to scroll
        if (variant == 0 && dialog.max_scroll() > 0) {
          dialog.handle_event(key_down(SDLK_END));
          paint_background(canvas);
          dialog.render(snapshot);
          if (!png_dir.empty()) {
            const std::string path = png_dir + "/" + font_case.name + "_" + config.name + "_" + std::to_string(t + 1) + "_" + tab_names[t] + "_scrolled.png";
            check(write_png(canvas, path), "write " + path);
          }
          dialog.handle_event(key_down(SDLK_HOME));
        }
      }
    }
    // The Windows integration tab in its other looks: not registered with the defaults, and registered for another copy in submenu placement.
    for (int look = 0; look < 2; ++look) {
      SettingsSnapshot snapshot = defaults_snapshot();
      if (look == 1) {
        set_explorer_registration_snapshot(&snapshot, "other", "D:/Some folder/with a long name/video-compare/video-compare-shell.exe");
        snapshot.set(SettingId::ExplorerEntryCompareWith, "off");
      }
      dialog.select_tab(SettingsTab::Windows);
      paint_background(canvas);
      dialog.render(snapshot);
      check(dialog.max_scroll() == 0 || config.h < 700, std::string("the Windows integration tab fits (") + (look == 0 ? "not registered" : "other copy") + "): " + label);
      if (!png_dir.empty()) {
        check(write_png(canvas, png_dir + "/" + font_case.name + "_" + config.name + (look == 0 ? "_5_windows_none.png" : "_5_windows_other.png")), "write windows png");
      }
    }
    // Hover look: pointer over a choice and over a tab.
    dialog.select_tab(SettingsTab::Display);
    SDL_Rect rect{};
    if (dialog.control_rect(SettingId::DisplayMode, 2, &rect)) {
      dialog.handle_event(mouse_move(rect.x + rect.w / 2, rect.y + rect.h / 2));
      paint_background(canvas);
      dialog.render(varied_snapshot());
      if (!png_dir.empty() && config.w == 1280) {
        check(write_png(canvas, png_dir + "/" + font_case.name + "_" + config.name + "_hover.png"), "write hover png");
      }
    }
  }
}

void test_rendering(const std::string& png_dir) {
  std::vector<FontCase> fonts = {
      {"scp", FontSelection{FontMode::SourceCodePro, {}}},
      {"inter", FontSelection{FontMode::Inter, {}}},
  };
  if (segoe_ui_available()) {
    fonts.insert(fonts.begin(), FontCase{"segoe", FontSelection{FontMode::SegoeUI, {}}});
  }
  for (const FontCase& font_case : fonts) {
    render_with_font(font_case, png_dir);
  }

  // The gear icon at the transport bar size and enlarged, in grey and amber.
  if (!png_dir.empty()) {
    Canvas canvas(260, 80);
    SDL_SetRenderDrawColor(canvas.renderer, 38, 42, 46, 255);
    SDL_RenderClear(canvas.renderer);
    draw_gear_icon(canvas.renderer, 24, 24, 9, SDL_Color{172, 176, 180, 255});
    draw_gear_icon(canvas.renderer, 64, 24, 9, SDL_Color{242, 182, 90, 255});
    draw_gear_icon(canvas.renderer, 120, 40, 28, SDL_Color{172, 176, 180, 255});
    draw_gear_icon(canvas.renderer, 200, 40, 16, SDL_Color{242, 182, 90, 255});
    check(write_png(canvas, png_dir + "/gear.png"), "write gear png");
  }
}

// Changing the font of an open dialog (the settings row does it) reopens the fonts at the next draw; the layout stays valid.
void test_font_change_while_open() {
  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, FontSelection{FontMode::SourceCodePro, {}});
  dialog.set_scale(1.0F);
  dialog.open();
  paint_background(canvas);
  dialog.render(varied_snapshot());
  const SDL_Rect before = dialog.dialog_rect();
  SDL_Rect first_choice{};
  check(dialog.control_rect(SettingId::DisplayMode, 0, &first_choice), "display mode choice 0 is shown before the font change");
  for (const FontMode mode : {FontMode::Inter, FontMode::SegoeUI, FontMode::SourceCodePro}) {
    dialog.set_font_selection(FontSelection{mode, {}});
    paint_background(canvas);
    dialog.render(varied_snapshot());
    SDL_Rect after_choice{};
    const SDL_Rect after = dialog.dialog_rect();
    check(after.x == before.x && after.y == before.y && after.w == before.w && after.h == before.h, "the dialog keeps its size when the font changes");
    check(dialog.control_rect(SettingId::DisplayMode, 0, &after_choice), "display mode choice 0 is shown after the font change");
  }
  // A custom file is a font for the dialog too (any font file works; the bundled one is not a file, so use the system's when present).
  if (segoe_ui_available()) {
    SegoeUiFiles files;
    check(find_segoe_ui_files(windows_fonts_directory(), &files), "the Segoe UI files are found");
    dialog.set_font_selection(FontSelection{FontMode::CustomFile, files.regular});
    paint_background(canvas);
    dialog.render(varied_snapshot());
    check(dialog.max_scroll() == 0, "the dialog draws with a custom font file");
  }
}

}  // namespace

// The read-only "In use now" row under Hardware decoding.
void test_hw_decoder_status() {
  // The text, for each case.
  check(hw_decoder_in_use_text("d3d11va", "d3d11va") == "In use now: d3d11va on both sides", "same hardware decoder on both sides");
  check(hw_decoder_in_use_text("d3d11va", "None") == "In use now: left d3d11va, right software", "hardware on the left, software on the right");
  check(hw_decoder_in_use_text("None", "cuda") == "In use now: left software, right cuda", "software on the left, hardware on the right");
  check(hw_decoder_in_use_text("d3d11va", "cuda") == "In use now: left d3d11va, right cuda", "two different hardware decoders");
  check(hw_decoder_in_use_text("None", "None") == "In use now: software on both sides", "software on both sides");
  check(hw_decoder_in_use_text("", "none") == "In use now: software on both sides", "an empty or lower-case none is software");

  // The snapshot: text and dot (green both hardware, amber mixed, grey software); an unknown value leaves the row alone.
  SettingsSnapshot snapshot;
  set_hw_decoder_snapshot(&snapshot, "d3d11va", "d3d11va");
  check(snapshot.labels[SettingId::HwDecoderInUse] == "In use now: d3d11va on both sides" && snapshot.status[SettingId::HwDecoderInUse] == "ok", "both hardware: text and green dot");
  set_hw_decoder_snapshot(&snapshot, "d3d11va", "None");
  check(snapshot.labels[SettingId::HwDecoderInUse] == "In use now: left d3d11va, right software" && snapshot.status[SettingId::HwDecoderInUse] == "warn", "mixed: text and amber dot");
  set_hw_decoder_snapshot(&snapshot, "None", "None");
  check(snapshot.labels[SettingId::HwDecoderInUse] == "In use now: software on both sides" && snapshot.status[SettingId::HwDecoderInUse] == "off", "both software: text and grey dot");
  SettingsSnapshot unknown;
  set_hw_decoder_snapshot(&unknown, "N/A", "d3d11va");
  check(unknown.labels.empty() && unknown.status.empty(), "an unknown value leaves the row as it is");

  // The descriptor: in the Performance tab, after Hardware decoding, with no key and no control.
  const SettingDescriptor* row = find_setting_descriptor(SettingId::HwDecoderInUse);
  check(row != nullptr && row->tab == SettingsTab::Performance && row->kind == SettingKind::Button && row->key.empty() && row->no_badge && row->button_label.empty(), "the row exists in the Performance tab, read-only");
  bool after_hwaccel = false;
  const std::vector<SettingDescriptor>& all = settings_descriptors();
  for (size_t i = 1; i < all.size(); ++i) {
    after_hwaccel = after_hwaccel || (all[i].id == SettingId::HwDecoderInUse && all[i - 1].id == SettingId::HwAccel);
  }
  check(after_hwaccel, "the row comes right after the Hardware decoding row");
  check(!is_action_setting(SettingId::HwDecoderInUse) && !is_session_setting(SettingId::HwDecoderInUse), "the row is neither an action nor a session control");

  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.set_scale(1.0F);
  dialog.open();
  dialog.select_tab(SettingsTab::Performance);
  SettingsSnapshot shown = defaults_snapshot();
  set_hw_decoder_snapshot(&shown, "d3d11va", "None");
  dialog.set_snapshot(shown);
  paint_background(canvas);
  dialog.render(shown);
  SDL_Rect hw{};
  SDL_Rect none{};
  check(dialog.control_rect(SettingId::HwAccel, 1, &hw) && !dialog.control_rect(SettingId::HwDecoderInUse, 0, &none), "the status row has no control to hit");
  // Clicks anywhere on the status row (just under the Hardware decoding row), including where a button would be, change nothing.
  const SDL_Rect content = dialog.content_rect();
  for (int dy = 6; dy < 56; dy += 10) {
    for (const int x : {content.x + 40, hw.x + hw.w / 2, content.x + content.w - 40}) {
      dialog.handle_event(mouse_down(x, hw.y + hw.h + dy));
    }
  }
  check(dialog.take_changes().empty(), "clicking the status row gives no change");
  // The longest text still fits the tab.
  set_hw_decoder_snapshot(&shown, "d3d11va", "cuda");
  dialog.render(shown);
  check(dialog.max_scroll() == 0, "the Performance tab with the status row fits without scrolling at scale 1");
}

// Writes the Performance tab for the three cases of the status row, at 100 % and 150 % (for a visual review).
void render_hw_status_pngs(const std::string& png_dir) {
  if (png_dir.empty()) {
    return;
  }
  const struct {
    const char* name;
    const char* left;
    const char* right;
  } cases[] = {{"both_hw", "d3d11va", "d3d11va"}, {"mixed", "d3d11va", "None"}, {"software", "None", "None"}};
  const struct {
    const char* name;
    int w;
    int h;
    float scale;
  } sizes[] = {{"ui100", 1280, 720, 1.0F}, {"ui150", 1600, 1000, 1.5F}};
  for (const auto& size : sizes) {
    Canvas canvas(size.w, size.h);
    SettingsDialog dialog(canvas.renderer, bundled_font());
    dialog.set_scale(size.scale);
    dialog.open();
    dialog.select_tab(SettingsTab::Performance);
    for (const auto& c : cases) {
      SettingsSnapshot snapshot = defaults_snapshot();
      set_hw_decoder_snapshot(&snapshot, c.left, c.right);
      paint_background(canvas);
      dialog.render(snapshot);
      check(write_png(canvas, png_dir + "/hwstatus_" + c.name + "_" + size.name + ".png"), "write hwstatus png");
    }
  }
}

// "Restart now": pending badges only on changed Restart rows, the footer button only while a change that a restart applies waits.
void test_restart_pending() {
  // Pure part: a Restart row is pending when its shown value differs from the session's; live rows and missing entries never are.
  {
    std::map<SettingId, std::string> shown;
    std::map<SettingId, std::string> session;
    shown[SettingId::HwAccel] = "none";
    session[SettingId::HwAccel] = "auto";
    shown[SettingId::FrameBufferSize] = "50";
    session[SettingId::FrameBufferSize] = "50";
    shown[SettingId::ToneMode] = "off";
    session[SettingId::ToneMode] = "mobius";  // a live setting: never pending
    shown[SettingId::AutoCrop] = "off";       // no session value: never pending
    shown[SettingId::HighDpi] = "off";
    session[SettingId::HighDpi] = "on";
    const std::set<SettingId> pending = pending_restart_settings(shown, session);
    check(pending == std::set<SettingId>({SettingId::HwAccel, SettingId::HighDpi}), "pending: the changed Restart rows only");
    SettingsSnapshot snapshot;
    snapshot.pending = {SettingId::HighDpi};
    check(!restart_now_available(snapshot), "a launch-only change does not offer Restart now");
    snapshot.pending.insert(SettingId::HwAccel);
    check(restart_now_available(snapshot), "a Restart change offers Restart now");
    check(is_launch_only_setting(SettingId::WindowSizeAtStart) && is_launch_only_setting(SettingId::StartFullscreen) && is_launch_only_setting(SettingId::HighDpi) && !is_launch_only_setting(SettingId::HwAccel),
          "launch-only: the window at start, fullscreen at start and high DPI");
    check(is_restart_setting(SettingId::HwAccel) && is_restart_setting(SettingId::HistogramWindow) && !is_restart_setting(SettingId::ToneMode) && !is_restart_setting(SettingId::HwDecoderInUse) &&
              !is_restart_setting(SettingId::ExplorerPlacement),
          "restart settings: not live, with a key, a badge allowed");
  }

  Canvas canvas(1280, 720);
  SettingsDialog dialog(canvas.renderer, bundled_font());
  dialog.open();
  SettingsSnapshot snapshot = defaults_snapshot();
  dialog.select_tab(SettingsTab::Performance);
  dialog.render(snapshot);
  SDL_Rect r;
  // At rest: no badge anywhere, no Restart now button.
  for (const SettingDescriptor& d : settings_descriptors()) {
    if (d.tab == SettingsTab::Performance) {
      check(!dialog.badge_rect(d.id, &r), "no badge at rest: " + d.label);
    }
  }
  check(dialog.restart_button_rect().w == 0, "no Restart now button at rest");

  // One pending Restart row: its badge, after its label, and the footer button left of Reset this tab.
  snapshot.pending = {SettingId::HwAccel};
  dialog.render(snapshot);
  check(dialog.badge_rect(SettingId::HwAccel, &r), "the changed row has a badge");
  SDL_Rect control;
  check(dialog.control_rect(SettingId::HwAccel, 0, &control) && r.x + r.w <= control.x, "the badge sits left of the control");
  check(!dialog.badge_rect(SettingId::FrameBufferSize, nullptr), "the other rows have none");
  const SDL_Rect restart = dialog.restart_button_rect();
  const SDL_Rect reset = dialog.reset_button_rect();
  check(restart.w > 0 && restart.x + restart.w <= reset.x && restart.y == reset.y && restart.h == reset.h, "Restart now sits left of Reset this tab, same size");
  check(!dialog.take_restart_request(), "no request before a click");
  click(dialog, restart);
  check(dialog.take_restart_request(), "a click on Restart now asks for a restart");
  check(!dialog.take_restart_request(), "the request is taken once");
  check(dialog.take_changes().empty(), "Restart now changes no setting");

  // A pending member of the scope toggles badges the whole row.
  snapshot.pending = {SettingId::VectorscopeWindow};
  dialog.render(snapshot);
  check(dialog.badge_rect(SettingId::HistogramWindow, nullptr) && dialog.badge_rect(SettingId::VectorscopeWindow, nullptr), "a joined row shows the badge of a member");

  // A launch-only change: a badge ("Next launch"), but no button.
  dialog.select_tab(SettingsTab::Display);
  snapshot.pending = {SettingId::StartFullscreen};
  dialog.render(snapshot);
  check(dialog.badge_rect(SettingId::WindowSizeAtStart, nullptr), "the Window at start row shows the badge of its Fullscreen button");
  check(dialog.restart_button_rect().w == 0, "a launch-only change offers no Restart now");
  check(!dialog.badge_rect(SettingId::DisplayMode, nullptr), "a live row never has a badge");
}

// PNGs of a tab at rest and with one pending Restart row plus the footer button, at 100 % and 150 %.
void render_restart_pngs(const std::string& png_dir) {
  if (png_dir.empty()) {
    return;
  }
  const struct {
    const char* name;
    int w;
    int h;
    float scale;
  } sizes[] = {{"ui100", 1280, 720, 1.0F}, {"ui150", 1600, 1000, 1.5F}};
  for (const auto& size : sizes) {
    Canvas canvas(size.w, size.h);
    SettingsDialog dialog(canvas.renderer, bundled_font());
    dialog.set_scale(size.scale);
    dialog.open();
    dialog.select_tab(SettingsTab::Performance);
    SettingsSnapshot snapshot = defaults_snapshot();
    paint_background(canvas);
    dialog.render(snapshot);
    check(write_png(canvas, png_dir + "/restart_rest_" + size.name + ".png"), "write restart rest png");
    snapshot.set(SettingId::HwAccel, "none");
    snapshot.pending = {SettingId::HwAccel};
    paint_background(canvas);
    dialog.render(snapshot);
    check(write_png(canvas, png_dir + "/restart_pending_" + size.name + ".png"), "write restart pending png");
    dialog.select_tab(SettingsTab::Display);
    snapshot.set(SettingId::HighDpi, "off");
    snapshot.pending = {SettingId::HighDpi, SettingId::HwAccel};
    paint_background(canvas);
    dialog.render(snapshot);
    check(write_png(canvas, png_dir + "/restart_nextlaunch_" + size.name + ".png"), "write restart next launch png");
  }
}

int main(int argc, char** argv) {
  SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
  if (SDL_Init(SDL_INIT_VIDEO) != 0 || TTF_Init() != 0) {
    std::fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
    return EXIT_FAILURE;
  }
  std::string png_dir;
  if (argc > 1) {
    png_dir = argv[1];
  } else if (const char* env = std::getenv("SETTINGS_DIALOG_PNG_DIR")) {
    png_dir = env;
  }

  test_hit_testing();
  test_restart_settings_and_about();
  test_windows_tab();
  test_closing();
  test_scrolling();
  test_rendering(png_dir);
  test_popover_behaviour();
  test_popover_footer();
  test_popover_greyed_row();
  test_popover_rendering(png_dir);
  test_font_change_while_open();
  test_hw_decoder_status();
  render_hw_status_pngs(png_dir);
  test_restart_pending();
  render_restart_pngs(png_dir);

  TTF_Quit();
  SDL_Quit();
  if (failures != 0) {
    std::fprintf(stderr, "test_settings_dialog: %d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("test_settings_dialog: all checks passed\n");
  return EXIT_SUCCESS;
}
