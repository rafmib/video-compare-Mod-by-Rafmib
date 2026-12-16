#include "app_icon.h"
#include <cstring>
#include "app_icons_data.h"

namespace {

constexpr int ICON_SIZE = 64;

const unsigned char* icon_pixels(const AppIcon icon) {
  switch (icon) {
    case AppIcon::Loupe:
      return APP_ICON_LOUPE_64;
    case AppIcon::Pixels:
      return APP_ICON_PIXELS_64;
    case AppIcon::Diagonal:
      return APP_ICON_DIAGONAL_64;
    case AppIcon::Split:
    default:
      return APP_ICON_SPLIT_64;
  }
}

}  // namespace

bool parse_app_icon(const std::string& text, AppIcon* out) {
  static const AppIcon ALL[] = {AppIcon::Split, AppIcon::Loupe, AppIcon::Pixels, AppIcon::Diagonal};
  for (const AppIcon icon : ALL) {
    if (text == app_icon_name(icon)) {
      if (out != nullptr) {
        *out = icon;
      }
      return true;
    }
  }
  return false;
}

const char* app_icon_name(const AppIcon icon) {
  switch (icon) {
    case AppIcon::Loupe:
      return "loupe";
    case AppIcon::Pixels:
      return "pixels";
    case AppIcon::Diagonal:
      return "diagonal";
    case AppIcon::Split:
    default:
      return "split";
  }
}

int app_icon_resource_id(const AppIcon icon) {
  switch (icon) {
    case AppIcon::Loupe:
      return 2;
    case AppIcon::Pixels:
      return 3;
    case AppIcon::Diagonal:
      return 4;
    case AppIcon::Split:
    default:
      return 1;
  }
}

SDL_Surface* create_app_icon_surface(const AppIcon icon) {
  SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, ICON_SIZE, ICON_SIZE, 32, SDL_PIXELFORMAT_RGBA32);
  if (surface == nullptr) {
    return nullptr;
  }
  const unsigned char* source = icon_pixels(icon);
  const size_t row_bytes = static_cast<size_t>(ICON_SIZE) * 4;
  if (SDL_MUSTLOCK(surface)) {
    SDL_LockSurface(surface);
  }
  for (int y = 0; y < ICON_SIZE; ++y) {
    std::memcpy(static_cast<unsigned char*>(surface->pixels) + static_cast<size_t>(y) * surface->pitch, source + static_cast<size_t>(y) * row_bytes, row_bytes);
  }
  if (SDL_MUSTLOCK(surface)) {
    SDL_UnlockSurface(surface);
  }
  return surface;
}
