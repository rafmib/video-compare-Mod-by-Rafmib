#pragma once
#include <SDL2/SDL.h>
#include <string>

// The application icons the user can choose with --app-icon (and, later, in the settings dialog).
enum class AppIcon { Split, Loupe, Pixels, Diagonal };

// Accepts "split", "loupe", "pixels" or "diagonal"; returns false (and leaves *out alone) for anything else.
bool parse_app_icon(const std::string& text, AppIcon* out);

// The name used on the command line and in the settings file.
const char* app_icon_name(AppIcon icon);

// Resource ID of the icon in src/video_compare.rc (Windows executable): 1 split, 2 loupe, 3 pixels, 4 diagonal.
int app_icon_resource_id(AppIcon icon);

// New 64x64 32-bit RGBA surface (bytes R, G, B, A) built from the pixels in app_icons_data.h; the caller frees it.
// Returns nullptr when SDL cannot create the surface.
SDL_Surface* create_app_icon_surface(AppIcon icon);
