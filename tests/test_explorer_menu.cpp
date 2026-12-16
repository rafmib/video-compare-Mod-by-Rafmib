// Tests of the Explorer menu registry code. Everything is written below HKEY_CURRENT_USER\Software\VideoCompareModTests\Classes, never
// below the real Software\Classes, and the whole test key is deleted at the end.
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include "explorer_menu.h"
#include "settings_store.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

int failures = 0;

void check(const bool condition, const std::string& what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << std::endl;
    ++failures;
  }
}

template <typename A, typename B>
void check_equal(const A& actual, const B& expected, const std::string& what) {
  if (!(actual == expected)) {
    std::ostringstream message;
    message << what << " (got [" << actual << "], expected [" << expected << "])";
    check(false, message.str());
  }
}

#ifdef _WIN32

const char* const TEST_BASE = "Software\\VideoCompareModTests";
const char* const TEST_ROOT = "Software\\VideoCompareModTests\\Classes";

// The program the commands start, with a space and a non-ASCII letter on purpose; the icons live in another file.
const std::string LAUNCHER = "C:\\Program Files\\vc caf\xC3\xA9\\video-compare-shell.exe";
const std::string MAIN_EXE = "C:\\Program Files\\vc caf\xC3\xA9\\video-compare.exe";

std::wstring wide(const std::string& text) {
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  std::wstring result(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, &result[0], count);
  result.resize(static_cast<size_t>(count) - 1);
  return result;
}

void delete_test_base() {
  RegDeleteTreeW(HKEY_CURRENT_USER, wide(TEST_BASE).c_str());
}

bool create_value(const std::string& path, const std::string& name, const std::string& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, wide(path).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  const std::wstring w = wide(value);
  const bool ok = RegSetValueExW(key, wide(name).c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(w.c_str()), static_cast<DWORD>((w.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  RegCloseKey(key);
  return ok;
}

std::string value_of(const std::string& subkey, const std::string& name) {
  std::string value = "<missing>";
  explorer_read_value(TEST_ROOT, subkey, name, &value);
  return value;
}

bool exists(const std::string& subkey) {
  return explorer_key_exists(std::string(TEST_ROOT) + "\\" + subkey);
}

ExplorerRegistration registration(const int icon_id) {
  ExplorerRegistration r;
  r.classes_root = TEST_ROOT;
  r.command_exe = LAUNCHER;
  r.icon_exe = MAIN_EXE;
  r.icon_id = icon_id;
  r.notify_shell = false;
  return r;
}

std::string shell_key(const std::string& extension, const std::string& name) {
  return "SystemFileAssociations\\" + extension + "\\shell\\" + name;
}

// True when no key of ours is left anywhere: the submenu key, and every extension's shell key with the prefix.
bool nothing_of_ours_left() {
  if (exists(EXPLORER_SUBMENU_KEY)) {
    return false;
  }
  for (const std::string& extension : explorer_all_extensions()) {
    if (exists(shell_key(extension, EXPLORER_KEY_PREFIX))) {
      return false;
    }
    for (int i = 0; i < EXPLORER_ENTRY_COUNT; ++i) {
      if (exists(shell_key(extension, std::string(EXPLORER_KEY_PREFIX) + "." + explorer_entry_key_name(static_cast<ExplorerEntry>(i))))) {
        return false;
      }
    }
  }
  return true;
}

void test_settings_text() {
  SettingsStore store;
  ExplorerMenuSettings defaults = explorer_settings_from_store(store);
  check_equal(explorer_extensions_text(defaults), ".mkv .mp4 .m2ts .ts .mov .webm .hevc", "default extensions");
  check(!defaults.top_level, "default placement is the submenu");
  check(defaults.entry(ExplorerEntry::Compare) && defaults.entry(ExplorerEntry::SetLeft) && defaults.entry(ExplorerEntry::CompareWithLeft) && defaults.entry(ExplorerEntry::CompareWith), "default entries are all on");

  ExplorerMenuSettings changed;
  changed.set_extension(".avi", true);
  changed.set_extension(".TS", false);
  changed.top_level = true;
  changed.entries[static_cast<int>(ExplorerEntry::CompareWith)] = false;
  explorer_settings_to_store(changed, &store);
  std::string text;
  check(store.get("explorer-extensions", &text), "explorer-extensions is stored");
  check_equal(text, ".mkv .mp4 .m2ts .mov .webm .hevc .avi", "extensions keep the order of the full list");
  check(store.get("explorer-placement", &text) && text == "top", "placement stored as top");
  check(store.get("explorer-entries", &text) && text == "compare setleft comparewithleft", "entries stored as a word list");
  check(store.to_command_line_tokens().empty(), "the explorer-* keys never become command-line tokens");

  const ExplorerMenuSettings again = explorer_settings_from_store(store);
  check(again.top_level && again.has_extension(".avi") && !again.has_extension(".ts") && !again.entry(ExplorerEntry::CompareWith) && again.entry(ExplorerEntry::SetLeft), "settings read back from the store");

  store.set("explorer-extensions", "none");
  store.set("explorer-entries", "none");
  const ExplorerMenuSettings none = explorer_settings_from_store(store);
  check(none.extensions.empty(), "none is an empty extension list");
  check(!none.entry(ExplorerEntry::Compare) && !none.entry(ExplorerEntry::CompareWith), "none is an empty entry list");
  store.set("explorer-extensions", "nonsense words");
  store.set("explorer-entries", "nonsense");
  store.set("explorer-placement", "sideways");
  const ExplorerMenuSettings junk = explorer_settings_from_store(store);
  check(junk.extensions == explorer_default_extensions() && junk.entry(ExplorerEntry::Compare) && !junk.top_level, "unreadable values keep the defaults");

  check_equal(explorer_command_exe("\"C:\\a b\\x.exe\" --explorer-add \"%1\""), "C:\\a b\\x.exe", "command exe, quoted");
  check_equal(explorer_command_exe("C:\\x.exe --explorer-add %1"), "C:\\x.exe", "command exe, unquoted");
}

void test_submenu_registration() {
  ExplorerMenuSettings settings;
  settings.set_extension(".avi", true);
  settings.set_extension(".webm", false);
  std::string error;
  check(explorer_register(registration(3), settings, &error), "submenu registration succeeds: " + error);

  const std::string icon = "\"" + MAIN_EXE + "\",-3";
  for (const std::string& extension : {std::string(".mkv"), std::string(".mp4"), std::string(".avi"), std::string(".hevc")}) {
    const std::string key = shell_key(extension, EXPLORER_KEY_PREFIX);
    check(exists(key), "parent key exists for " + extension);
    check_equal(value_of(key, ""), "", "default value of the parent key for " + extension);
    check_equal(value_of(key, "MUIVerb"), "Video-compare", "MUIVerb of the parent key for " + extension);
    check_equal(value_of(key, "Icon"), icon, "Icon of the parent key for " + extension);
    check_equal(value_of(key, "ExtendedSubCommandsKey"), "VideoCompareMod.Menu", "ExtendedSubCommandsKey for " + extension);
    check_equal(value_of(key, "MultiSelectModel"), "Player", "MultiSelectModel of the parent key for " + extension);
  }
  check(!exists(shell_key(".webm", EXPLORER_KEY_PREFIX)), "an extension that is not ticked has no key");
  check(!exists(shell_key(".y4m", EXPLORER_KEY_PREFIX)), "an extension that was never offered by default has no key");

  const char* const names[4] = {"01Compare", "02SetLeft", "03CompareWithLeft", "04CompareWith"};
  const char* const titles[4] = {"Compare selected videos", "Set as left reference", "Compare with left reference", "Compare with\xE2\x80\xA6"};
  const char* const options[4] = {"--explorer-add", "--explorer-set-left", "--explorer-compare-with-left", "--explorer-compare-with"};
  for (int i = 0; i < 4; ++i) {
    const std::string key = std::string("VideoCompareMod.Menu\\shell\\") + names[i];
    check_equal(value_of(key, "MUIVerb"), titles[i], std::string("MUIVerb of ") + names[i]);
    check_equal(value_of(key, "Icon"), icon, std::string("Icon of ") + names[i]);
    check_equal(value_of(key + "\\command", ""), "\"" + LAUNCHER + "\" " + options[i] + " \"%1\"", std::string("command of ") + names[i]);
    check_equal(value_of(key, "MultiSelectModel"), i == 0 ? "Player" : "<missing>", std::string("MultiSelectModel of ") + names[i]);
  }
  check(!exists(shell_key(".mkv", std::string(EXPLORER_KEY_PREFIX) + ".01Compare")), "no top level key in submenu placement");

  // Status: the commands name the launcher.
  check(explorer_status(TEST_ROOT, {LAUNCHER, MAIN_EXE}).state == ExplorerState::Registered, "status Registered");
  check(explorer_status(TEST_ROOT, {"C:\\PROGRAM FILES\\VC CAF\xC3\xA9\\VIDEO-COMPARE-SHELL.EXE"}).state == ExplorerState::Registered, "the path is compared without case");
  const ExplorerStatus other = explorer_status(TEST_ROOT, {"D:\\elsewhere\\video-compare-shell.exe"});
  check(other.state == ExplorerState::RegisteredOther, "status Registered for another copy");
  check_equal(other.command_exe, LAUNCHER, "the other copy's path is reported");

  // Changing the icon while registered rewrites every Icon value (7 parent keys + 4 entries).
  const int rewritten = explorer_set_icon(registration(2), &error);
  check_equal(rewritten, 11, "icon rewrite count (7 parent keys + 4 entries)");
  const std::string icon2 = "\"" + MAIN_EXE + "\",-2";
  check_equal(value_of(shell_key(".mkv", EXPLORER_KEY_PREFIX), "Icon"), icon2, "parent Icon after the change");
  check_equal(value_of(shell_key(".avi", EXPLORER_KEY_PREFIX), "Icon"), icon2, "parent Icon of .avi after the change");
  check_equal(value_of("VideoCompareMod.Menu\\shell\\03CompareWithLeft", "Icon"), icon2, "entry Icon after the change");
  check_equal(value_of("VideoCompareMod.Menu\\shell\\01Compare", "MultiSelectModel"), "Player", "the icon change leaves the other values");

  // Re-registering with fewer entries and no extension left over: nothing of the first registration remains.
  ExplorerMenuSettings smaller;
  smaller.extensions = {".mkv"};
  smaller.entries[static_cast<int>(ExplorerEntry::CompareWith)] = false;
  smaller.entries[static_cast<int>(ExplorerEntry::SetLeft)] = false;
  check(explorer_register(registration(1), smaller, &error), "re-registration succeeds");
  check(!exists(shell_key(".mp4", EXPLORER_KEY_PREFIX)) && !exists(shell_key(".avi", EXPLORER_KEY_PREFIX)), "re-registration removes the extensions that are no longer ticked");
  check(!exists("VideoCompareMod.Menu\\shell\\04CompareWith") && !exists("VideoCompareMod.Menu\\shell\\02SetLeft"), "untoggled entries are not written");
  check(exists("VideoCompareMod.Menu\\shell\\01Compare") && exists("VideoCompareMod.Menu\\shell\\03CompareWithLeft"), "ticked entries are written");
  check(!exists("SystemFileAssociations\\.mp4"), "the emptied parent key of a removed extension is gone");

  check(explorer_unregister(TEST_ROOT, false, &error), "unregister succeeds: " + error);
  check(nothing_of_ours_left(), "unregister leaves nothing of ours");
  check(explorer_status(TEST_ROOT, {LAUNCHER}).state == ExplorerState::NotRegistered, "status Not registered after unregister");
  check(explorer_status(TEST_ROOT, {LAUNCHER}).command_exe.empty(), "no command path when not registered");
  check(!exists("SystemFileAssociations"), "unregister also removes the parent keys that registering created");
}

void test_top_level_registration() {
  ExplorerMenuSettings settings;
  settings.extensions = {".mkv", ".ts"};
  settings.top_level = true;
  settings.entries[static_cast<int>(ExplorerEntry::CompareWith)] = false;
  std::string error;
  check(explorer_register(registration(4), settings, &error), "top level registration succeeds: " + error);

  const std::string icon = "\"" + MAIN_EXE + "\",-4";
  for (const std::string& extension : {std::string(".mkv"), std::string(".ts")}) {
    check(!exists(shell_key(extension, EXPLORER_KEY_PREFIX)), "no submenu parent key in top level placement for " + extension);
    const std::string compare = shell_key(extension, "VideoCompareMod.01Compare");
    check_equal(value_of(compare, "MUIVerb"), "Compare selected videos", "top level MUIVerb for " + extension);
    check_equal(value_of(compare, "Icon"), icon, "top level Icon for " + extension);
    check_equal(value_of(compare, "MultiSelectModel"), "Player", "top level MultiSelectModel for " + extension);
    check_equal(value_of(compare + "\\command", ""), "\"" + LAUNCHER + "\" --explorer-add \"%1\"", "top level command for " + extension);
    check_equal(value_of(shell_key(extension, "VideoCompareMod.02SetLeft") + "\\command", ""), "\"" + LAUNCHER + "\" --explorer-set-left \"%1\"", "top level set-left command for " + extension);
    check_equal(value_of(shell_key(extension, "VideoCompareMod.03CompareWithLeft"), "MultiSelectModel"), "<missing>", "only the compare entry is multi-select");
    check(!exists(shell_key(extension, "VideoCompareMod.04CompareWith")), "an unticked entry is not written at top level for " + extension);
  }
  check(!exists("VideoCompareMod.Menu"), "no submenu key in top level placement");
  check(explorer_status(TEST_ROOT, {LAUNCHER}).state == ExplorerState::Registered, "status Registered at top level");
  check(explorer_status(TEST_ROOT, {"D:\\other.exe"}).state == ExplorerState::RegisteredOther, "status Registered for another copy at top level");

  // Switching to the submenu removes the top level keys.
  settings.top_level = false;
  check(explorer_register(registration(4), settings, &error), "switching to the submenu succeeds");
  check(!exists(shell_key(".mkv", "VideoCompareMod.01Compare")) && exists(shell_key(".mkv", EXPLORER_KEY_PREFIX)) && exists("VideoCompareMod.Menu"), "switching placement leaves only the new layout");

  check(explorer_unregister(TEST_ROOT, false, &error), "second unregister succeeds");
  check(nothing_of_ours_left(), "nothing left after the second unregister");
  check(explorer_unregister(TEST_ROOT, false, &error), "unregistering when nothing is registered succeeds");
}

void test_refusals_and_other_keys() {
  std::string error;
  ExplorerMenuSettings no_extension;
  no_extension.extensions.clear();
  check(!explorer_register(registration(1), no_extension, &error) && !error.empty(), "no extension is refused");
  ExplorerMenuSettings no_entry;
  for (bool& e : no_entry.entries) {
    e = false;
  }
  check(!explorer_register(registration(1), no_entry, &error) && !error.empty(), "no entry is refused");
  check(nothing_of_ours_left(), "a refused registration writes nothing");

  // Keys of another program stay: unregister only deletes the VideoCompareMod keys.
  create_value(std::string(TEST_ROOT) + "\\SystemFileAssociations\\.mkv\\shell\\OtherToolCompare\\command", "", "\"C:\\other\\tool.exe\" \"%1\"");
  create_value(std::string(TEST_ROOT) + "\\SystemFileAssociations\\.mkv\\shell\\OtherToolCompare", "MUIVerb", "Other tool");
  create_value(std::string(TEST_ROOT) + "\\OtherTool.Menu\\shell\\01", "MUIVerb", "Other");
  ExplorerMenuSettings settings;
  check(explorer_register(registration(1), settings, &error), "registration next to another program's keys");
  check(exists(shell_key(".mkv", EXPLORER_KEY_PREFIX)), "ours is written");
  check(explorer_unregister(TEST_ROOT, false, &error), "unregister next to another program's keys");
  check(nothing_of_ours_left(), "ours is gone");
  check_equal(value_of(shell_key(".mkv", "OtherToolCompare"), "MUIVerb"), "Other tool", "another program's entry stays");
  check_equal(value_of(shell_key(".mkv", "OtherToolCompare") + "\\command", ""), "\"C:\\other\\tool.exe\" \"%1\"", "another program's command stays");
  check_equal(value_of("OtherTool.Menu\\shell\\01", "MUIVerb"), "Other", "another program's submenu stays");
  check(exists("SystemFileAssociations\\.mkv\\shell"), "the shell key that holds another program's entry stays");
  check(!exists("SystemFileAssociations\\.mp4"), "the parent keys that were empty are gone");
}


// The registry commands point to video-compare-shell.exe: registering is refused when it is not next to video-compare.exe.
void test_launcher_availability() {
  const std::string main_exe = "C:\\Program Files\\vc\\video-compare.exe";
  check_equal(explorer_launcher_path(main_exe), "C:\\Program Files\\vc\\video-compare-shell.exe", "the launcher is next to video-compare.exe");
  check(explorer_launcher_path("video-compare.exe").empty(), "no folder, no launcher path");

  char temp[MAX_PATH + 2];
  const DWORD length = GetTempPathA(MAX_PATH + 1, temp);
  const std::string folder = std::string(temp, length) + "vc_explorer_launcher_check_" + std::to_string(GetCurrentProcessId());
  CreateDirectoryA(folder.c_str(), nullptr);
  const std::string launcher = folder + "\\video-compare-shell.exe";
  std::string error;
  check(!explorer_launcher_available(launcher, &error), "a missing launcher is refused");
  check(error.find("video-compare-shell.exe was not found") != std::string::npos && error.find(launcher) != std::string::npos, "the refusal names the launcher and its folder: " + error);
  check(!explorer_launcher_available("", nullptr), "an empty launcher path is refused");
  HANDLE file = CreateFileA(launcher.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    CloseHandle(file);
  }
  error.clear();
  check(explorer_launcher_available(launcher, &error) && error.empty(), "an existing launcher is accepted");
  DeleteFileA(launcher.c_str());
  RemoveDirectoryA(folder.c_str());
  check(GetFileAttributesA(folder.c_str()) == INVALID_FILE_ATTRIBUTES, "the scratch folder is deleted");
}

#endif

}  // namespace

int main() {
#ifdef _WIN32
  delete_test_base();
  check(!explorer_key_exists(TEST_BASE), "the test key does not exist before the test");
  test_settings_text();
  test_submenu_registration();
  test_top_level_registration();
  test_refusals_and_other_keys();
  test_launcher_availability();
  delete_test_base();
  check(!explorer_key_exists(TEST_BASE), "the test key is deleted at the end");
#else
  std::cout << "test_explorer_menu: skipped (Windows only)" << std::endl;
#endif
  if (failures > 0) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "test_explorer_menu: all checks passed" << std::endl;
  return 0;
}
