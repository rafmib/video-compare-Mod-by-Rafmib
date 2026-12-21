#pragma once
#include <set>
#include <string>
#include <vector>
#include "argagg.h"
#include "settings_store.h"

// Argument list helpers for "Restart now" in the settings dialog: the next session runs with the same options, except that the
// settings the user changed win over the command line.

// Removes every occurrence of the argagg options named in option_names (definition names, such as "hwaccel") from tokens (no
// program name), with argagg's own reading rules: "--long value", "--long=value", "-x value", "-xvalue", groups of short flags
// ("-vb": only the dropped letters go), and "--" after which everything is positional. Positional arguments and other options stay
// in their order. A token that argagg would reject is kept as it is (the parse that follows reports it).
std::vector<std::string> drop_options(const std::vector<std::string>& tokens, const argagg::parser& parser, const std::set<std::string>& option_names);

// The argagg definition names a settings key stands for: the option of SETTINGS_KEYS and the options that set the same thing
// ("hwaccel" also drops "left-hwaccel" and "right-hwaccel", "auto-crop" also "disable-auto-crop", "high-dpi" both "high-dpi" and
// "no-high-dpi"). Empty for a key that is not in SETTINGS_KEYS.
std::set<std::string> restart_option_names(const std::string& settings_key, const argagg::parser& parser);

// The option tokens of the changed keys only, from the store (same spelling as SettingsStore::to_command_line_tokens()).
std::vector<std::string> appended_setting_tokens(const SettingsStore& store, const std::set<std::string>& changed_keys);

// The token list of the next session: drop the options of every changed key (restart_option_names), append the changed settings
// (appended_setting_tokens) at the end, where they win. When the appended tokens turn the on-demand history on, an auto-loop
// option is dropped too, and the reverse: the two cannot be combined.
std::vector<std::string> rebuild_restart_tokens(const std::vector<std::string>& tokens, const argagg::parser& parser, const SettingsStore& store, const std::set<std::string>& changed_keys);
