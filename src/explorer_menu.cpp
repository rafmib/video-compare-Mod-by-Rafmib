#include "utf8_win.h"
#ifdef _WIN32
#include <shlobj.h>
#endif
#include "explorer_menu.h"
#include <algorithm>
#include <cctype>
#include <cstdio>

namespace {

const char* const ENTRY_TOKENS[EXPLORER_ENTRY_COUNT] = {"compare", "setleft", "comparewithleft", "comparewith"};
const char* const ENTRY_KEY_NAMES[EXPLORER_ENTRY_COUNT] = {"01Compare", "02SetLeft", "03CompareWithLeft", "04CompareWith"};
const char* const ENTRY_TITLES[EXPLORER_ENTRY_COUNT] = {"Compare selected videos", "Set as left reference", "Compare with left reference", "Compare with\xE2\x80\xA6"};
const char* const ENTRY_OPTIONS[EXPLORER_ENTRY_COUNT] = {"--explorer-add", "--explorer-set-left", "--explorer-compare-with-left", "--explorer-compare-with"};

std::string lower(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return text;
}

std::vector<std::string> split_words(const std::string& text) {
  std::vector<std::string> words;
  std::string current;
  for (const char ch : text) {
    if (ch == ' ' || ch == '\t' || ch == ',' || ch == ';') {
      if (!current.empty()) {
        words.push_back(current);
        current.clear();
      }
    } else {
      current.push_back(ch);
    }
  }
  if (!current.empty()) {
    words.push_back(current);
  }
  return words;
}

bool starts_with_prefix(const std::string& name) {
  const std::string prefix = EXPLORER_KEY_PREFIX;
  return name.size() >= prefix.size() && lower(name.substr(0, prefix.size())) == lower(prefix);
}

}  // namespace

const char* explorer_entry_token(const ExplorerEntry entry) {
  return ENTRY_TOKENS[static_cast<int>(entry)];
}

const char* explorer_entry_key_name(const ExplorerEntry entry) {
  return ENTRY_KEY_NAMES[static_cast<int>(entry)];
}

const char* explorer_entry_title(const ExplorerEntry entry) {
  return ENTRY_TITLES[static_cast<int>(entry)];
}

const char* explorer_entry_option(const ExplorerEntry entry) {
  return ENTRY_OPTIONS[static_cast<int>(entry)];
}

ExplorerMenuSettings::ExplorerMenuSettings() : extensions{explorer_default_extensions()} {}

bool ExplorerMenuSettings::has_extension(const std::string& extension) const {
  return std::find(extensions.begin(), extensions.end(), lower(extension)) != extensions.end();
}

void ExplorerMenuSettings::set_extension(const std::string& extension, const bool on) {
  const std::string wanted = lower(extension);
  std::vector<std::string> result;
  for (const std::string& known : explorer_all_extensions()) {
    const bool present = known == wanted ? on : has_extension(known);
    if (present) {
      result.push_back(known);
    }
  }
  extensions = result;
}

ExplorerMenuSettings explorer_settings_from_store(const SettingsStore& store) {
  ExplorerMenuSettings settings;
  std::string value;
  // A value that names nothing known keeps the defaults; "none" is how an empty selection is written.
  if (store.get("explorer-extensions", &value)) {
    const std::vector<std::string> words = split_words(lower(value));
    std::vector<std::string> list;
    for (const std::string& known : explorer_all_extensions()) {
      for (const std::string& word : words) {
        if (word == known || "." + word == known) {
          list.push_back(known);
          break;
        }
      }
    }
    if (!list.empty()) {
      settings.extensions = list;
    } else if (words.size() == 1 && words[0] == "none") {
      settings.extensions.clear();
    }
  }
  if (store.get("explorer-placement", &value)) {
    const std::string placement = lower(value);
    settings.top_level = placement == "top" || placement == "top-level" || placement == "toplevel";
  }
  if (store.get("explorer-entries", &value)) {
    const std::vector<std::string> words = split_words(lower(value));
    bool listed[EXPLORER_ENTRY_COUNT] = {false, false, false, false};
    bool any = false;
    for (const std::string& word : words) {
      for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
        if (word == ENTRY_TOKENS[i]) {
          listed[i] = true;
          any = true;
        }
      }
    }
    if (any) {
      for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
        settings.entries[i] = listed[i];
      }
    } else if (words.size() == 1 && words[0] == "none") {
      for (bool& entry : settings.entries) {
        entry = false;
      }
    }
  }
  return settings;
}

std::string explorer_extensions_text(const ExplorerMenuSettings& settings) {
  std::string text;
  for (const std::string& known : explorer_all_extensions()) {
    if (settings.has_extension(known)) {
      text += (text.empty() ? "" : " ") + known;
    }
  }
  return text.empty() ? "none" : text;
}

std::string explorer_entries_text(const ExplorerMenuSettings& settings) {
  std::string text;
  for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
    if (settings.entries[i]) {
      text += (text.empty() ? "" : " ") + std::string(ENTRY_TOKENS[i]);
    }
  }
  return text.empty() ? "none" : text;
}

void explorer_settings_to_store(const ExplorerMenuSettings& settings, SettingsStore* store) {
  store->set("explorer-extensions", explorer_extensions_text(settings));
  store->set("explorer-placement", settings.top_level ? "top" : "submenu");
  store->set("explorer-entries", explorer_entries_text(settings));
}

std::string explorer_command_exe(const std::string& command) {
  size_t start = command.find_first_not_of(" \t");
  if (start == std::string::npos) {
    return std::string();
  }
  if (command[start] == '"') {
    const size_t end = command.find('"', start + 1);
    return end == std::string::npos ? command.substr(start + 1) : command.substr(start + 1, end - start - 1);
  }
  const size_t end = command.find(' ', start);
  return end == std::string::npos ? command.substr(start) : command.substr(start, end - start);
}

#ifdef _WIN32

namespace {

std::string last_error_text(const char* what, const LONG code) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s (registry error %ld)", what, static_cast<long>(code));
  return buffer;
}

std::string join_path(const std::string& a, const std::string& b) {
  return a.empty() ? b : a + "\\" + b;
}

bool set_string(HKEY key, const char* name, const std::string& value) {
  const std::wstring wide_name = utf8_to_wide(name);
  const std::wstring wide_value = utf8_to_wide(value);
  const DWORD bytes = static_cast<DWORD>((wide_value.size() + 1) * sizeof(wchar_t));
  return RegSetValueExW(key, wide_name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(wide_value.c_str()), bytes) == ERROR_SUCCESS;
}

struct Value {
  const char* name;  // "" is the default value
  std::string data;
};

// Creates HKEY_CURRENT_USER\<path> and sets the values.
bool write_key(const std::string& path, const std::vector<Value>& values, std::string* error) {
  HKEY key = nullptr;
  const std::wstring wide_path = utf8_to_wide(path);
  const LONG result = RegCreateKeyExW(HKEY_CURRENT_USER, wide_path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
  if (result != ERROR_SUCCESS) {
    if (error != nullptr) {
      *error = last_error_text(("Cannot create the registry key " + path).c_str(), result);
    }
    return false;
  }
  bool ok = true;
  for (const Value& value : values) {
    if (!set_string(key, value.name, value.data)) {
      ok = false;
      if (error != nullptr) {
        *error = "Cannot write the registry value " + std::string(value.name) + " of " + path;
      }
    }
  }
  RegCloseKey(key);
  return ok;
}

std::string icon_value(const ExplorerRegistration& registration) {
  return "\"" + registration.icon_exe + "\",-" + std::to_string(registration.icon_id);
}

std::string command_value(const ExplorerRegistration& registration, const ExplorerEntry entry) {
  return "\"" + registration.command_exe + "\" " + explorer_entry_option(entry) + " \"%1\"";
}

std::string shell_path(const std::string& root, const std::string& extension) {
  return join_path(join_path(join_path(root, "SystemFileAssociations"), extension), "shell");
}

// Names of the subkeys of HKEY_CURRENT_USER\<path> (empty when the key does not exist).
std::vector<std::string> subkey_names(const std::string& path) {
  std::vector<std::string> names;
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return names;
  }
  for (DWORD index = 0;; ++index) {
    wchar_t buffer[512];
    DWORD size = sizeof(buffer) / sizeof(buffer[0]);
    if (RegEnumKeyExW(key, index, buffer, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
      break;
    }
    names.push_back(wide_to_utf8(std::wstring(buffer, size)));
  }
  RegCloseKey(key);
  return names;
}

// Deletes HKEY_CURRENT_USER\<path> when it has neither subkeys nor values.
void delete_key_if_empty(const std::string& path) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return;
  }
  DWORD subkeys = 0;
  DWORD values = 0;
  const LONG result = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  if (result == ERROR_SUCCESS && subkeys == 0 && values == 0) {
    RegDeleteKeyW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str());
  }
}

void notify_shell_changed() {
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

// Every key of ours directly below a "shell" key (the extension's), by full path.
std::vector<std::string> own_shell_keys(const std::string& root) {
  std::vector<std::string> paths;
  for (const std::string& extension : explorer_all_extensions()) {
    const std::string shell = shell_path(root, extension);
    for (const std::string& name : subkey_names(shell)) {
      if (starts_with_prefix(name)) {
        paths.push_back(join_path(shell, name));
      }
    }
  }
  return paths;
}

bool read_string(const std::string& path, const std::string& name, std::string* out) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
    return false;
  }
  DWORD type = 0;
  DWORD bytes = 0;
  const std::wstring wide_name = utf8_to_wide(name);
  LONG result = RegQueryValueExW(key, wide_name.c_str(), nullptr, &type, nullptr, &bytes);
  bool ok = false;
  if (result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    result = RegQueryValueExW(key, wide_name.c_str(), nullptr, &type, reinterpret_cast<BYTE*>(&buffer[0]), &size);
    if (result == ERROR_SUCCESS) {
      buffer.resize(size / sizeof(wchar_t));
      while (!buffer.empty() && buffer.back() == L'\0') {
        buffer.pop_back();
      }
      if (out != nullptr) {
        *out = wide_to_utf8(buffer);
      }
      ok = true;
    }
  }
  RegCloseKey(key);
  return ok;
}

}  // namespace

bool explorer_read_value(const std::string& classes_root, const std::string& subkey, const std::string& name, std::string* value) {
  return read_string(join_path(classes_root, subkey), name, value);
}

std::string explorer_running_exe_path() {
  std::wstring buffer(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) {
    return std::string();
  }
  buffer.resize(length);
  return wide_to_utf8(buffer);
}

std::string explorer_launcher_path(const std::string& exe_path) {
  const size_t pos = exe_path.find_last_of("/\\");
  if (pos == std::string::npos) {
    return std::string();
  }
  return exe_path.substr(0, pos + 1) + "video-compare-shell.exe";
}

bool explorer_launcher_available(const std::string& launcher_path, std::string* error) {
  const DWORD attributes = launcher_path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(utf8_to_wide(launcher_path).c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return true;
  }
  if (error != nullptr) {
    *error = "video-compare-shell.exe was not found next to video-compare.exe (" + (launcher_path.empty() ? std::string("unknown folder") : launcher_path) +
             "). Keep the two files in the same folder.";
  }
  return false;
}

bool explorer_key_exists(const std::string& path) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  RegCloseKey(key);
  return true;
}

bool explorer_unregister(const std::string& classes_root, const bool notify_shell, std::string* error) {
  bool ok = true;
  for (const std::string& extension : explorer_all_extensions()) {
    const std::string shell = shell_path(classes_root, extension);
    bool removed_any = false;
    for (const std::string& name : subkey_names(shell)) {
      if (!starts_with_prefix(name)) {
        continue;
      }
      const LONG result = RegDeleteTreeW(HKEY_CURRENT_USER, utf8_to_wide(join_path(shell, name)).c_str());
      if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
        ok = false;
        if (error != nullptr) {
          *error = last_error_text(("Cannot delete the registry key " + join_path(shell, name)).c_str(), result);
        }
      }
      removed_any = true;
    }
    if (removed_any) {
      // Parent keys that registering created and that are empty again go too; a key that holds anything else stays.
      delete_key_if_empty(shell);
      delete_key_if_empty(join_path(join_path(classes_root, "SystemFileAssociations"), extension));
    }
  }
  const LONG result = RegDeleteTreeW(HKEY_CURRENT_USER, utf8_to_wide(join_path(classes_root, EXPLORER_SUBMENU_KEY)).c_str());
  if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
    ok = false;
    if (error != nullptr) {
      *error = last_error_text("Cannot delete the submenu registry key", result);
    }
  }
  delete_key_if_empty(join_path(classes_root, "SystemFileAssociations"));
  if (notify_shell) {
    notify_shell_changed();
  }
  return ok;
}

bool explorer_register(const ExplorerRegistration& registration, const ExplorerMenuSettings& settings, std::string* error) {
  if (settings.extensions.empty()) {
    if (error != nullptr) {
      *error = "Tick at least one file type";
    }
    return false;
  }
  bool any_entry = false;
  for (const bool e : settings.entries) {
    any_entry = any_entry || e;
  }
  if (!any_entry) {
    if (error != nullptr) {
      *error = "Tick at least one menu entry";
    }
    return false;
  }
  if (registration.command_exe.empty()) {
    if (error != nullptr) {
      *error = "The program path is unknown";
    }
    return false;
  }

  // Start from a clean state: a changed placement or fewer extensions must not leave the old keys behind.
  if (!explorer_unregister(registration.classes_root, false, error)) {
    return false;
  }

  const std::string icon = icon_value(registration);
  const std::string& root = registration.classes_root;
  if (!settings.top_level) {
    // The entries live once, under the submenu key; every extension has a parent key that points at it.
    for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
      const ExplorerEntry entry = static_cast<ExplorerEntry>(i);
      if (!settings.entry(entry)) {
        continue;
      }
      const std::string key = join_path(join_path(join_path(root, EXPLORER_SUBMENU_KEY), "shell"), explorer_entry_key_name(entry));
      std::vector<Value> values = {{"MUIVerb", explorer_entry_title(entry)}, {"Icon", icon}};
      if (entry == ExplorerEntry::Compare) {
        values.push_back({"MultiSelectModel", "Player"});
      }
      if (!write_key(key, values, error) || !write_key(join_path(key, "command"), {{"", command_value(registration, entry)}}, error)) {
        return false;
      }
    }
    for (const std::string& extension : settings.extensions) {
      const std::string key = join_path(shell_path(root, extension), EXPLORER_KEY_PREFIX);
      const std::vector<Value> values = {{"", ""}, {"MUIVerb", EXPLORER_MENU_TITLE}, {"Icon", icon}, {"ExtendedSubCommandsKey", EXPLORER_SUBMENU_KEY}, {"MultiSelectModel", "Player"}};
      if (!write_key(key, values, error)) {
        return false;
      }
    }
  } else {
    for (const std::string& extension : settings.extensions) {
      for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
        const ExplorerEntry entry = static_cast<ExplorerEntry>(i);
        if (!settings.entry(entry)) {
          continue;
        }
        const std::string key = join_path(shell_path(root, extension), std::string(EXPLORER_KEY_PREFIX) + "." + explorer_entry_key_name(entry));
        std::vector<Value> values = {{"MUIVerb", explorer_entry_title(entry)}, {"Icon", icon}};
        if (entry == ExplorerEntry::Compare) {
          values.push_back({"MultiSelectModel", "Player"});
        }
        if (!write_key(key, values, error) || !write_key(join_path(key, "command"), {{"", command_value(registration, entry)}}, error)) {
          return false;
        }
      }
    }
  }
  if (registration.notify_shell) {
    notify_shell_changed();
  }
  return true;
}

int explorer_set_icon(const ExplorerRegistration& registration, std::string* error) {
  const std::string icon = icon_value(registration);
  std::vector<std::string> keys = own_shell_keys(registration.classes_root);
  const std::string submenu_shell = join_path(join_path(registration.classes_root, EXPLORER_SUBMENU_KEY), "shell");
  for (const std::string& name : subkey_names(submenu_shell)) {
    keys.push_back(join_path(submenu_shell, name));
  }
  int count = 0;
  for (const std::string& path : keys) {
    if (!read_string(path, "Icon", nullptr)) {
      continue;  // not one of the keys that carries an icon
    }
    HKEY key = nullptr;
    const LONG result = RegOpenKeyExW(HKEY_CURRENT_USER, utf8_to_wide(path).c_str(), 0, KEY_SET_VALUE, &key);
    if (result != ERROR_SUCCESS) {
      if (error != nullptr) {
        *error = last_error_text(("Cannot open the registry key " + path).c_str(), result);
      }
      continue;
    }
    if (set_string(key, "Icon", icon)) {
      ++count;
    }
    RegCloseKey(key);
  }
  if (count > 0 && registration.notify_shell) {
    notify_shell_changed();
  }
  return count;
}

ExplorerStatus explorer_status(const std::string& classes_root, const std::vector<std::string>& own_exes) {
  ExplorerStatus status;
  std::string command;
  bool found = false;
  // Submenu placement: the commands live under the submenu key.
  for (int i = 0; i < EXPLORER_ENTRY_COUNT && !found; ++i) {
    const std::string key = join_path(join_path(join_path(join_path(classes_root, EXPLORER_SUBMENU_KEY), "shell"), ENTRY_KEY_NAMES[i]), "command");
    found = read_string(key, "", &command);
  }
  // Top level placement: the commands live under each extension.
  for (size_t e = 0; e < explorer_all_extensions().size() && !found; ++e) {
    const std::string shell = shell_path(classes_root, explorer_all_extensions()[e]);
    for (int i = 0; i < EXPLORER_ENTRY_COUNT && !found; ++i) {
      found = read_string(join_path(join_path(shell, std::string(EXPLORER_KEY_PREFIX) + "." + ENTRY_KEY_NAMES[i]), "command"), "", &command);
    }
  }
  if (!found) {
    return status;
  }
  status.command_exe = explorer_command_exe(command);
  const std::string named = lower(status.command_exe);
  status.state = ExplorerState::RegisteredOther;
  for (const std::string& own : own_exes) {
    if (!own.empty() && lower(own) == named) {
      status.state = ExplorerState::Registered;
    }
  }
  return status;
}

#else  // not Windows

bool explorer_read_value(const std::string&, const std::string&, const std::string&, std::string*) {
  return false;
}

bool explorer_key_exists(const std::string&) {
  return false;
}

std::string explorer_running_exe_path() {
  return std::string();
}

std::string explorer_launcher_path(const std::string&) {
  return std::string();
}

bool explorer_launcher_available(const std::string&, std::string* error) {
  if (error != nullptr) {
    *error = "Only available on Windows";
  }
  return false;
}

bool explorer_unregister(const std::string&, bool, std::string* error) {
  if (error != nullptr) {
    *error = "Only available on Windows";
  }
  return false;
}

bool explorer_register(const ExplorerRegistration&, const ExplorerMenuSettings&, std::string* error) {
  if (error != nullptr) {
    *error = "Only available on Windows";
  }
  return false;
}

int explorer_set_icon(const ExplorerRegistration&, std::string*) {
  return 0;
}

ExplorerStatus explorer_status(const std::string&, const std::vector<std::string>&) {
  return ExplorerStatus{};
}

#endif
