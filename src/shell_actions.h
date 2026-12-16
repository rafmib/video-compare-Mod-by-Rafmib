#pragma once
#include <SDL2/SDL.h>
#include <string>

// Native desktop actions of the settings dialog. On systems other than Windows they do nothing (the dialog hides the buttons).

// True where the file picker and the "open folder" action exist (Windows).
bool native_shell_actions_available();

// Native "save as" picker for the exported options file; returns the UTF-8 path, or "" when cancelled or unavailable.
// default_name is the suggested file name; parent may be null.
[[nodiscard]] std::string pick_options_file_save_path(SDL_Window* parent, const std::string& default_name);

// Opens a folder (UTF-8 path) in the file manager. Returns false when it cannot be opened.
bool open_folder_in_shell(const std::string& folder);
