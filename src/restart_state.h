#pragma once
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include "display.h"
#include "settings_store.h"
#include "tone_map.h"

enum class SeekMode;
enum class SeekAccuracy;

// What "Restart now" in the settings dialog carries from one session to the next one in the same process (docs/restart-settings-plan.md).
// A session is one VideoCompare from construction to the end of operator(). main.cpp starts the next session with the same files and
// options, the changed settings winning over the command line, and this state.
struct RestartState {
  bool active{false};      // the previous session ended for a restart: restore what follows
  int generation{0};       // restarts done in this process so far (1 in the session after the first restart)
  std::set<std::string> changed_keys;  // settings keys changed in the dialog before the restart (all restarts so far)
  std::shared_ptr<SettingsStore> settings_store;  // the store of the previous session (in memory, already saved)

  // Position: the displayed left frame, as seconds on the timeline of the time display (the pasted timestamp timeline).
  bool position_known{false};
  double position_seconds{0.0};
  int64_t left_frame_pts{0};  // for the log: the left frame pts (AV_TIME_BASE units) that was shown

  size_t active_right_index{0};
  int64_t manual_right_time_shift{0};  // AV_TIME_BASE units, on top of --time-shift (frame shifts and Auto video sync)

  // Settings owned by VideoCompare, as they were at the restart.
  ToneSettings tone{};
  bool dither{true};
  bool use_10_bpc{false};
  SeekMode seek_mode{};  // opaque here, defined in config.h
  SeekAccuracy seek_accuracy{};
  Display::Loop auto_loop_mode{Display::Loop::Off};
  bool scopes_open[3]{false, false, false};  // histogram, vectorscope, waveform

  Display::RestartView view;
};
