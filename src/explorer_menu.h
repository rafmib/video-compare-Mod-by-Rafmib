#pragma once
#include <string>
#include <vector>
#include "explorer_extensions.h"
#include "settings_store.h"

// The Explorer context menu of video-compare: registry layout, registration, status. Windows only; on other systems every
// registry function fails with "Only available on Windows" and explorer_status() reports "not registered".
//
// Everything is written below HKEY_CURRENT_USER\<classes_root> (Software\Classes in the program), so no administrator rights are needed.
// Every key this code creates starts with "VideoCompareMod"; unregistering deletes only keys with that prefix.

// Key name prefix of everything this program registers.
constexpr const char* EXPLORER_KEY_PREFIX = "VideoCompareMod";
// Key (below the classes root) that holds the entries of the submenu.
constexpr const char* EXPLORER_SUBMENU_KEY = "VideoCompareMod.Menu";
// The classes root of the program (below HKEY_CURRENT_USER).
constexpr const char* EXPLORER_CLASSES_ROOT = "Software\\Classes";
// Title of the submenu entry.
constexpr const char* EXPLORER_MENU_TITLE = "Video-compare";

enum class ExplorerEntry { Compare, SetLeft, CompareWithLeft, CompareWith };
constexpr int EXPLORER_ENTRY_COUNT = 4;

const char* explorer_entry_token(ExplorerEntry entry);     // "compare", "setleft", "comparewithleft", "comparewith" (settings file spelling)
const char* explorer_entry_key_name(ExplorerEntry entry);  // "01Compare", "02SetLeft", "03CompareWithLeft", "04CompareWith"
const char* explorer_entry_title(ExplorerEntry entry);     // menu text, e.g. "Compare selected videos"
const char* explorer_entry_option(ExplorerEntry entry);    // command-line option the command runs, e.g. "--explorer-add"

// File extensions: explorer_default_extensions() and explorer_all_extensions() (see explorer_extensions.h).

// The user's choices, as stored in the settings file (explorer-extensions, explorer-placement, explorer-entries).
struct ExplorerMenuSettings {
  std::vector<std::string> extensions;  // ticked extensions
  bool top_level{false};                // placement: entries directly in the menu instead of a "Video-compare" submenu
  bool entries[EXPLORER_ENTRY_COUNT]{true, true, true, true};
  ExplorerMenuSettings();
  bool entry(ExplorerEntry e) const { return entries[static_cast<int>(e)]; }
  bool has_extension(const std::string& extension) const;
  void set_extension(const std::string& extension, bool on);  // keeps the order of explorer_all_extensions()
};

// Reads the three keys (missing or empty keys give the defaults) and writes them back. The store is not saved here.
ExplorerMenuSettings explorer_settings_from_store(const SettingsStore& store);
void explorer_settings_to_store(const ExplorerMenuSettings& settings, SettingsStore* store);
// The text of the three keys, for the tests and the dialog.
std::string explorer_extensions_text(const ExplorerMenuSettings& settings);
std::string explorer_entries_text(const ExplorerMenuSettings& settings);

// What a registration writes. command_exe is the program the commands start (the GUI launcher), icon_exe the file that holds the
// icon resources (video-compare.exe), icon_id the resource ID (see app_icon_resource_id).
struct ExplorerRegistration {
  std::string classes_root{EXPLORER_CLASSES_ROOT};  // below HKEY_CURRENT_USER
  std::string command_exe;
  std::string icon_exe;
  int icon_id{1};
  bool notify_shell{true};  // SHChangeNotify(SHCNE_ASSOCCHANGED) after writing
};

// Writes the keys for the ticked extensions (after deleting every key of ours, so a changed placement leaves nothing behind).
// Fails with *error set when no extension or no entry is ticked, or the registry refuses.
bool explorer_register(const ExplorerRegistration& registration, const ExplorerMenuSettings& settings, std::string* error);

// Deletes VideoCompareMod and every VideoCompareMod.* key under shell for every extension of explorer_all_extensions(), and the submenu key.
// Nothing else is touched (keys of other programs, empty parent keys that were not left empty by us stay).
bool explorer_unregister(const std::string& classes_root, bool notify_shell, std::string* error);

// Rewrites the Icon value of every key of ours that has one (the entries and the submenu parent) to "<icon_exe>",-<icon_id>.
// Returns the number of values rewritten; 0 when nothing is registered.
int explorer_set_icon(const ExplorerRegistration& registration, std::string* error);

enum class ExplorerState { NotRegistered, Registered, RegisteredOther };
struct ExplorerStatus {
  ExplorerState state{ExplorerState::NotRegistered};
  std::string command_exe;  // the program named by the first registered command (empty when not registered)
};
// Registered when a command of ours exists and names one of own_exes (compared without case); RegisteredOther when it names another file.
ExplorerStatus explorer_status(const std::string& classes_root, const std::vector<std::string>& own_exes);

// The program a command line such as `"C:\x\a.exe" --explorer-add "%1"` starts: the first quoted part, or the text up to the first space.
std::string explorer_command_exe(const std::string& command);

// Full path (UTF-8) of the running executable; empty when it cannot be found.
std::string explorer_running_exe_path();
// video-compare-shell.exe in the folder of exe_path (the program the registry commands start: it runs the --explorer-* commands and
// starts video-compare.exe without a console window). "" off Windows. The file may be missing: see explorer_launcher_available.
std::string explorer_launcher_path(const std::string& exe_path);
// False, with *error set to a message for the user, when the launcher is not at launcher_path: registering is then refused, because
// video-compare.exe itself does not understand the --explorer-* options.
bool explorer_launcher_available(const std::string& launcher_path, std::string* error);

// Reads one REG_SZ value of HKEY_CURRENT_USER\<classes_root>\<subkey> ("" name is the default value). False when missing.
bool explorer_read_value(const std::string& classes_root, const std::string& subkey, const std::string& name, std::string* value);
// True when the key HKEY_CURRENT_USER\<path> exists.
bool explorer_key_exists(const std::string& path);
