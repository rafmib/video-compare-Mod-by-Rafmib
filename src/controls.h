#pragma once
#include <string>
#include <utility>
#include <vector>

// The keyboard and mouse controls, grouped by what they do. One list feeds the help panel (H), `--show-controls` and, by hand, the
// README: keep the three in step.
//
// ControlEntry::key is written the way it is printed in the console: keys of one combination are joined with '+' ("Ctrl+Shift+T"),
// alternatives are separated by " / " ("F4 / Shift+F4"), and a key that is the character '+' is written as such ("Ctrl++", "+ / -").
// The help panel draws one keycap per key (see parse_key_chips).
struct ControlEntry {
  std::string key;
  std::string description;
};

struct ControlSection {
  std::string title;
  std::vector<ControlEntry> entries;
  std::string note;  // optional, one or two sentences about the whole group
};

const std::vector<ControlSection>& get_control_sections();

// The keys of a ControlEntry::key string: one list per alternative, one string per key of the combination.
// "Ctrl+Shift+T" -> {{"Ctrl", "Shift", "T"}}; "F4 / Shift+F4" -> {{"F4"}, {"Shift", "F4"}}; "+ / Ctrl++" -> {{"+"}, {"Ctrl", "+"}}.
std::vector<std::vector<std::string>> parse_key_chips(const std::string& key);

// The text printed by `--show-controls`: every group with its title, note and entries, keys in a column, descriptions wrapped at
// `width` characters.
std::string format_controls_text(size_t width = 100);
