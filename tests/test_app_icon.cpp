#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "app_icon.h"

namespace {

int failures = 0;

void check(const bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

Uint32 pixel_at(SDL_Surface* surface, const int x, const int y) {
  return *reinterpret_cast<const Uint32*>(static_cast<const unsigned char*>(surface->pixels) + y * surface->pitch + x * 4);
}

}  // namespace

int main() {
  const AppIcon icons[] = {AppIcon::Split, AppIcon::Loupe, AppIcon::Pixels, AppIcon::Diagonal};
  const char* names[] = {"split", "loupe", "pixels", "diagonal"};

  for (int i = 0; i < 4; ++i) {
    check(std::string(app_icon_name(icons[i])) == names[i], "app_icon_name matches the command-line spelling");
    AppIcon parsed = AppIcon::Split;
    check(parse_app_icon(names[i], &parsed) && parsed == icons[i], "parse_app_icon round trip");
    check(app_icon_resource_id(icons[i]) == i + 1, "resource IDs are 1 split, 2 loupe, 3 pixels, 4 diagonal");
  }

  AppIcon untouched = AppIcon::Pixels;
  check(!parse_app_icon("foo", &untouched), "unknown name is rejected");
  check(untouched == AppIcon::Pixels, "a rejected name leaves the output alone");
  check(!parse_app_icon("", &untouched), "empty name is rejected");
  check(!parse_app_icon("Loupe", &untouched), "names are lower case");
  check(!parse_app_icon("loupe ", &untouched), "no trailing space accepted");
  check(parse_app_icon("diagonal", nullptr), "a null output pointer is allowed");

  for (int i = 0; i < 4; ++i) {
    SDL_Surface* surface = create_app_icon_surface(icons[i]);
    check(surface != nullptr, "surface is created");
    if (surface == nullptr) {
      continue;
    }
    check(surface->w == 64 && surface->h == 64, "surface is 64x64");
    check(surface->format->format == SDL_PIXELFORMAT_RGBA32, "surface is RGBA (bytes R, G, B, A)");
    const Uint32 centre = pixel_at(surface, 32, 32);
    const Uint32 corner = pixel_at(surface, 0, 0);
    Uint8 r = 0, g = 0, b = 0, a = 0;
    SDL_GetRGBA(centre, surface->format, &r, &g, &b, &a);
    check(a == 255, "centre pixel is opaque");
    SDL_GetRGBA(corner, surface->format, &r, &g, &b, &a);
    check(a == 0, "corner pixel is transparent");
    SDL_FreeSurface(surface);
  }

  if (failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("test_app_icon: all checks passed\n");
  return EXIT_SUCCESS;
}
