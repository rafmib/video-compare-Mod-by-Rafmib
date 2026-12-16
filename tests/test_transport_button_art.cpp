// Renders the Loop and Auto sync transport buttons on a software surface and checks that every icon actually
// produces pixels (SDL_RenderGeometry needs a vertex colour with a real alpha) and that the state colours and the
// dashed "searching" border are applied.
//
// Set TRANSPORT_BUTTON_ART_OUT_DIR to a folder to also save PNG previews of the 4 loop and 4 sync states
// (scale 1 and scale 3).
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "source_code_pro_regular_ttf.h"
#include "transport_button_art.h"

namespace art = transport_button_art;

namespace {

constexpr SDL_Color PANEL{18, 21, 24, 255};
constexpr SDL_Color BUTTON_FILL{34, 39, 44, 255};
constexpr SDL_Color NORMAL_BORDER{78, 86, 94, 255};

int failures = 0;

void check(const bool ok, const std::string& what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", what.c_str());
    ++failures;
  }
}

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t size) {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t n = 0; n < 256; ++n) {
      uint32_t c = n;
      for (int k = 0; k < 8; ++k) {
        c = (c & 1U) ? 0xEDB88320U ^ (c >> 1) : c >> 1;
      }
      table[n] = c;
    }
    ready = true;
  }
  for (size_t i = 0; i < size; ++i) {
    crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
  }
  return crc;
}

void put_be32(std::vector<uint8_t>& out, const uint32_t v) {
  out.push_back(static_cast<uint8_t>(v >> 24));
  out.push_back(static_cast<uint8_t>(v >> 16));
  out.push_back(static_cast<uint8_t>(v >> 8));
  out.push_back(static_cast<uint8_t>(v));
}

void put_chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
  put_be32(out, static_cast<uint32_t>(data.size()));
  std::vector<uint8_t> body(type, type + 4);
  body.insert(body.end(), data.begin(), data.end());
  out.insert(out.end(), body.begin(), body.end());
  put_be32(out, crc32_update(0xFFFFFFFFU, body.data(), body.size()) ^ 0xFFFFFFFFU);
}

// Minimal PNG writer (RGB, stored deflate blocks) so the test needs no image library.
bool write_png(const std::string& path, const SDL_Surface* surface) {
  const int w = surface->w;
  const int h = surface->h;
  std::vector<uint8_t> raw;
  raw.reserve(static_cast<size_t>(h) * (1 + static_cast<size_t>(w) * 3));
  for (int y = 0; y < h; ++y) {
    raw.push_back(0);
    const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(surface->pixels) + static_cast<size_t>(y) * surface->pitch);
    for (int x = 0; x < w; ++x) {
      raw.push_back(static_cast<uint8_t>(row[x] >> 16));
      raw.push_back(static_cast<uint8_t>(row[x] >> 8));
      raw.push_back(static_cast<uint8_t>(row[x]));
    }
  }
  std::vector<uint8_t> z = {0x78, 0x01};
  uint32_t a = 1;
  uint32_t b = 0;
  for (const uint8_t byte : raw) {
    a = (a + byte) % 65521U;
    b = (b + a) % 65521U;
  }
  for (size_t pos = 0; pos < raw.size(); pos += 65535) {
    const size_t n = std::min<size_t>(65535, raw.size() - pos);
    z.push_back(pos + n >= raw.size() ? 1 : 0);
    z.push_back(static_cast<uint8_t>(n));
    z.push_back(static_cast<uint8_t>(n >> 8));
    z.push_back(static_cast<uint8_t>(~n));
    z.push_back(static_cast<uint8_t>((~n) >> 8));
    z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
  }
  put_be32(z, (b << 16) | a);

  std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<uint8_t> ihdr;
  put_be32(ihdr, static_cast<uint32_t>(w));
  put_be32(ihdr, static_cast<uint32_t>(h));
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
  put_chunk(png, "IHDR", ihdr);
  put_chunk(png, "IDAT", z);
  put_chunk(png, "IEND", {});

  FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    return false;
  }
  const bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
  std::fclose(f);
  return ok;
}

struct Button {
  std::string name;
  bool is_loop;
  art::LoopIconKind loop;
  art::SyncIconKind sync;
  std::string label;
};

class Canvas {
 public:
  Canvas(const int w, const int h) {
    surface_ = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    renderer_ = surface_ != nullptr ? SDL_CreateSoftwareRenderer(surface_) : nullptr;
    if (renderer_ != nullptr) {
      SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
      SDL_SetRenderDrawColor(renderer_, PANEL.r, PANEL.g, PANEL.b, 255);
      SDL_RenderClear(renderer_);
    }
  }
  ~Canvas() {
    if (renderer_ != nullptr) {
      SDL_DestroyRenderer(renderer_);
    }
    if (surface_ != nullptr) {
      SDL_FreeSurface(surface_);
    }
  }
  bool ok() const { return renderer_ != nullptr; }
  void clear() {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, PANEL.r, PANEL.g, PANEL.b, 255);
    SDL_RenderClear(renderer_);
  }
  SDL_Renderer* renderer() const { return renderer_; }
  SDL_Surface* surface() const { return surface_; }
  SDL_Color pixel(const int x, const int y) const {
    const uint32_t p = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(surface_->pixels) + static_cast<size_t>(y) * surface_->pitch)[x];
    return SDL_Color{static_cast<uint8_t>(p >> 16), static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p), 255};
  }
  // Pixels in the rect that differ from the given colour.
  int count_not(const SDL_Rect& r, const SDL_Color& bg) const {
    int n = 0;
    for (int y = r.y; y < r.y + r.h; ++y) {
      for (int x = r.x; x < r.x + r.w; ++x) {
        const SDL_Color c = pixel(x, y);
        n += (c.r != bg.r || c.g != bg.g || c.b != bg.b) ? 1 : 0;
      }
    }
    return n;
  }

 private:
  SDL_Surface* surface_{nullptr};
  SDL_Renderer* renderer_{nullptr};
};

struct Drawn {
  SDL_Rect rect;
  art::ContentLayout layout;
  art::ButtonStyle style;
  int text_w;
  int text_h;
};

Drawn draw_button(Canvas& canvas, TTF_Font* font, const Button& button, const int x, const int y, const int h, const float scale, const uint32_t ticks, const int reserved_text_w) {
  int text_w = 0;
  int text_h = 0;
  TTF_SizeUTF8(font, button.label.c_str(), &text_w, &text_h);
  const art::ContentMetrics metrics = art::content_metrics(h, scale);
  const SDL_Rect rect{x, y, art::button_width(metrics, std::max(text_w, reserved_text_w)), h};

  SDL_SetRenderDrawColor(canvas.renderer(), BUTTON_FILL.r, BUTTON_FILL.g, BUTTON_FILL.b, 230);
  SDL_RenderFillRect(canvas.renderer(), &rect);

  const art::ButtonStyle style = button.is_loop ? art::loop_style(button.loop, NORMAL_BORDER) : art::sync_style(button.sync, NORMAL_BORDER);
  art::draw_button_border(canvas.renderer(), rect, style, scale);
  const art::ContentLayout layout = art::layout_content(rect, metrics, 0);
  if (button.is_loop) {
    art::draw_loop_icon(canvas.renderer(), layout.icon, button.loop, style.icon);
  } else {
    art::draw_sync_icon(canvas.renderer(), layout.icon, button.sync, ticks, style.icon);
  }

  SDL_Surface* text = TTF_RenderUTF8_Blended(font, button.label.c_str(), art::text_color(style.text));
  SDL_Texture* texture = text != nullptr ? SDL_CreateTextureFromSurface(canvas.renderer(), text) : nullptr;
  if (texture != nullptr) {
    SDL_Rect text_rect{layout.text_x, y + (h - text_h) / 2, text_w, text_h};
    SDL_RenderCopy(canvas.renderer(), texture, nullptr, &text_rect);
    SDL_DestroyTexture(texture);
  }
  if (text != nullptr) {
    SDL_FreeSurface(text);
  }
  return Drawn{rect, layout, style, text_w, text_h};
}

SDL_Rect inset(const SDL_Rect& r, const int by) {
  return SDL_Rect{r.x + by, r.y + by, r.w - 2 * by, r.h - 2 * by};
}

}  // namespace

int main() {
  SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
  if (SDL_Init(SDL_INIT_VIDEO) != 0 || TTF_Init() != 0) {
    std::fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
    return EXIT_FAILURE;
  }
  const char* out_dir = std::getenv("TRANSPORT_BUTTON_ART_OUT_DIR");

  const std::vector<Button> loops = {
      {"loop_off", true, art::LoopIconKind::Off, art::SyncIconKind::Idle, "OFF"},
      {"loop_fw", true, art::LoopIconKind::Forward, art::SyncIconKind::Idle, "FW"},
      {"loop_bw", true, art::LoopIconKind::Backward, art::SyncIconKind::Idle, "BW"},
      {"loop_pp", true, art::LoopIconKind::PingPong, art::SyncIconKind::Idle, "PP"},
  };
  const std::vector<Button> syncs = {
      {"sync_idle", false, art::LoopIconKind::Off, art::SyncIconKind::Idle, "Sync"},
      {"sync_searching", false, art::LoopIconKind::Off, art::SyncIconKind::Searching, "Sync\xE2\x80\xA6"},
      {"sync_applied", false, art::LoopIconKind::Off, art::SyncIconKind::Applied, "+0.417 s"},
      {"sync_nomatch", false, art::LoopIconKind::Off, art::SyncIconKind::NoMatch, "No match"},
  };

  for (const float scale : {1.0F, 3.0F}) {
    SDL_RWops* rw = SDL_RWFromConstMem(SOURCE_CODE_PRO_REGULAR_TTF, SOURCE_CODE_PRO_REGULAR_TTF_LEN);
    TTF_Font* font = TTF_OpenFontRW(rw, 1, static_cast<int>(12.0F * scale + 0.5F));
    if (font == nullptr) {
      std::fprintf(stderr, "Font failed: %s\n", SDL_GetError());
      return EXIT_FAILURE;
    }
    const int button_h = static_cast<int>(27.0F * scale + 0.5F);
    int unused_h = 0;
    int loop_reserved_w = 0;
    TTF_SizeUTF8(font, "OFF", &loop_reserved_w, &unused_h);
    const int margin = static_cast<int>(8.0F * scale);
    const int gap = static_cast<int>(7.0F * scale);
    const std::string tag = scale == 1.0F ? "x1" : "x3";

    for (const bool loop_row : {true, false}) {
      const std::vector<Button>& row = loop_row ? loops : syncs;
      Canvas canvas(static_cast<int>(560.0F * scale), button_h + margin * 2);
      if (!canvas.ok()) {
        std::fprintf(stderr, "Renderer failed: %s\n", SDL_GetError());
        return EXIT_FAILURE;
      }

      int x = margin;
      for (const Button& button : row) {
        const Drawn drawn = draw_button(canvas, font, button, x, margin, button_h, scale, 120, loop_row ? loop_reserved_w : 0);
        const std::string what = button.name + "@" + tag;

        // The icon must draw pixels (this is what fails when the geometry colour has alpha 0).
        const SDL_Color under_icon = canvas.pixel(drawn.layout.icon.x, drawn.layout.icon.y);
        check(canvas.count_not(drawn.layout.icon, under_icon) > drawn.layout.icon.w, what + " icon draws pixels");
        // The label must draw pixels.
        const SDL_Rect text_box{drawn.layout.text_x, margin + (button_h - drawn.text_h) / 2, drawn.text_w, drawn.text_h};
        check(canvas.count_not(text_box, canvas.pixel(text_box.x - 1, text_box.y)) > 4, what + " label draws pixels");

        // Border colour: opaque accents are exact on the middle of the top edge.
        const SDL_Color top = canvas.pixel(drawn.rect.x + drawn.rect.w / 2, drawn.rect.y);
        const bool accent = drawn.style.border.a == 255;
        if (accent && !drawn.style.dashed_border) {
          check(top.r == drawn.style.border.r && top.g == drawn.style.border.g && top.b == drawn.style.border.b, what + " accent border colour");
        }
        if (button.is_loop && button.loop == art::LoopIconKind::Off) {
          check(!accent, what + " off keeps the normal border");
        }
        if (button.is_loop && button.loop != art::LoopIconKind::Off) {
          check(top.r == art::ACCENT_GREEN.r && top.g == art::ACCENT_GREEN.g && top.b == art::ACCENT_GREEN.b, what + " active loop has the green border");
        }
        if (drawn.style.dashed_border) {
          int on = 0;
          int off = 0;
          for (int px = drawn.rect.x + 1; px < drawn.rect.x + drawn.rect.w - 1; ++px) {
            const SDL_Color c = canvas.pixel(px, drawn.rect.y);
            (c.r == art::ACCENT_AMBER.r && c.g == art::ACCENT_AMBER.g ? on : off)++;
          }
          check(on > 4 && off > 4, what + " dashed border has dashes and gaps");
        }
        // The fill below the border must stay the normal (non highlighted) button fill (blended at 230).
        const SDL_Color fill = canvas.pixel(drawn.rect.x + 2, drawn.rect.y + drawn.rect.h - 3);
        check(fill.g < 70, what + " normal fill (no solid green)");

        x += drawn.rect.w + gap;
      }
      check(x < canvas.surface()->w, "row fits the canvas @" + tag);

      if (out_dir != nullptr && *out_dir != '\0') {
        const std::string path = std::string(out_dir) + "/" + (loop_row ? "loop_states_" : "sync_states_") + tag + ".png";
        check(write_png(path, canvas.surface()), "write " + path);
      }
    }

    // The Searching arc turns with the ticks, and the reserved width keeps the other buttons from shifting.
    {
      Canvas a(button_h * 2, button_h * 2);
      Canvas b(button_h * 2, button_h * 2);
      const SDL_Rect icon{button_h / 2, button_h / 2, static_cast<int>(button_h * 0.7F), static_cast<int>(button_h * 0.7F)};
      art::draw_sync_icon(a.renderer(), icon, art::SyncIconKind::Searching, 0, art::ACCENT_AMBER);
      art::draw_sync_icon(b.renderer(), icon, art::SyncIconKind::Searching, 500, art::ACCENT_AMBER);
      bool differs = false;
      for (int py = 0; py < button_h * 2 && !differs; ++py) {
        for (int px = 0; px < button_h * 2; ++px) {
          const SDL_Color ca = a.pixel(px, py);
          const SDL_Color cb = b.pixel(px, py);
          if (ca.r != cb.r || ca.g != cb.g || ca.b != cb.b) {
            differs = true;
            break;
          }
        }
      }
      check(differs, "searching arc rotates with the ticks @" + tag);
    }

    // The geometry cache must draw exactly what an uncached call draws, and rebuild when the icon state changes.
    {
      const int size = button_h * 2;
      const SDL_Rect icon{button_h / 2, button_h / 2, static_cast<int>(button_h * 0.7F), static_cast<int>(button_h * 0.7F)};
      auto same_pixels = [&](Canvas& a, Canvas& b) {
        for (int py = 0; py < size; ++py) {
          for (int px = 0; px < size; ++px) {
            const SDL_Color ca = a.pixel(px, py);
            const SDL_Color cb = b.pixel(px, py);
            if (ca.r != cb.r || ca.g != cb.g || ca.b != cb.b || ca.a != cb.a) {
              return false;
            }
          }
        }
        return true;
      };
      art::IconGeometryCache loop_cache;
      art::IconGeometryCache sync_cache;
      for (int round = 0; round < 2; ++round) {
        const art::LoopIconKind loop_kinds[] = {art::LoopIconKind::Off, art::LoopIconKind::Forward, art::LoopIconKind::PingPong, art::LoopIconKind::Backward};
        for (const art::LoopIconKind kind : loop_kinds) {
          Canvas plain(size, size);
          Canvas first(size, size);
          Canvas again(size, size);
          art::draw_loop_icon(plain.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR);
          art::draw_loop_icon(first.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR, &loop_cache);
          art::draw_loop_icon(again.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR, &loop_cache);
          check(same_pixels(plain, first) && same_pixels(plain, again), "cached loop icon matches uncached @" + tag);
        }
        const art::SyncIconKind sync_kinds[] = {art::SyncIconKind::Idle, art::SyncIconKind::Applied, art::SyncIconKind::NoMatch};
        for (const art::SyncIconKind kind : sync_kinds) {
          Canvas plain(size, size);
          Canvas cached(size, size);
          art::draw_sync_icon(plain.renderer(), icon, kind, 0, art::ACCENT_GREEN);
          art::draw_sync_icon(cached.renderer(), icon, kind, 0, art::ACCENT_GREEN, &sync_cache);
          art::draw_sync_icon(cached.renderer(), icon, kind, 0, art::ACCENT_GREEN, &sync_cache);
          check(same_pixels(plain, cached), "cached sync icon matches uncached @" + tag);
        }
      }
      // Searching is animated: drawing it with a cache must neither use nor overwrite the cached idle geometry.
      Canvas idle_cached(size, size);
      art::draw_sync_icon(idle_cached.renderer(), icon, art::SyncIconKind::NoMatch, 0, art::ACCENT_GREEN, &sync_cache);
      Canvas searching(size, size);
      art::draw_sync_icon(searching.renderer(), icon, art::SyncIconKind::Searching, 250, art::ACCENT_AMBER, &sync_cache);
      check(sync_cache.kind == static_cast<int>(art::SyncIconKind::NoMatch), "searching arc is not cached @" + tag);
    }

    // The texture cache must draw exactly the pixels of the geometry path (every state, several icon positions,
    // including a non-zero offset and the same texture reused at another position), keep its texture while the key
    // is unchanged, rebuild on another state / size / colour, and leave the renderer state as it found it.
    {
      const int size = button_h * 3;
      const int icon_size = static_cast<int>(button_h * 0.7F);
      auto same_pixels = [&](Canvas& a, Canvas& b, const int allowed = 0) {
        int different = 0;
        for (int py = 0; py < size; ++py) {
          for (int px = 0; px < size; ++px) {
            const SDL_Color ca = a.pixel(px, py);
            const SDL_Color cb = b.pixel(px, py);
            if (ca.r != cb.r || ca.g != cb.g || ca.b != cb.b) {
              if (different == allowed) {
                std::fprintf(stderr, "first differing pixel (%d,%d): %d,%d,%d vs %d,%d,%d\n", px, py, ca.r, ca.g, ca.b, cb.r, cb.g, cb.b);
              }
              ++different;
            }
          }
        }
        if (different > allowed) {
          std::fprintf(stderr, "%d differing pixels\n", different);
        }
        return different <= allowed;
      };
      const SDL_Rect positions[] = {{button_h / 2, button_h / 2, icon_size, icon_size}, {button_h + 3, button_h - 1, icon_size, icon_size}, {7, 5, icon_size, icon_size}, {0, 0, icon_size, icon_size}};
      // One renderer for every textured draw: the texture belongs to it (the cache is released before it goes away).
      Canvas textured(size, size);
      art::IconTextureCache loop_texture;
      art::IconTextureCache sync_texture;
      int icons_with_pixels = 0;
      for (const SDL_Rect& icon : positions) {
        // The geometry is the same list of vertices translated by the icon position; at another position float rounding can
        // move a vertex across a pixel centre, so a pixel on an edge may differ. At the origin the result must be exact.
        const int tolerance = (icon.x == 0 && icon.y == 0) ? 0 : 2;
        const art::LoopIconKind loop_kinds[] = {art::LoopIconKind::Off, art::LoopIconKind::Forward, art::LoopIconKind::PingPong, art::LoopIconKind::Backward};
        for (const art::LoopIconKind kind : loop_kinds) {
          Canvas plain(size, size);
          art::draw_loop_icon(plain.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR);
          textured.clear();
          art::draw_loop_icon(textured.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR, nullptr, &loop_texture);
          const bool first_ok = same_pixels(plain, textured, tolerance);
          SDL_Texture* built = loop_texture.texture;
          textured.clear();
          art::draw_loop_icon(textured.renderer(), icon, kind, art::LOOP_ACTIVE_COLOR, nullptr, &loop_texture);
          check(built != nullptr && loop_texture.texture == built, "loop texture kept while the key is unchanged @" + tag);
          check(first_ok && same_pixels(plain, textured, tolerance), "textured loop icon is pixel identical to geometry @" + tag);
          icons_with_pixels += plain.count_not(icon, PANEL) > 0 ? 1 : 0;
        }
        const art::SyncIconKind sync_kinds[] = {art::SyncIconKind::Idle, art::SyncIconKind::Applied, art::SyncIconKind::NoMatch};
        for (const art::SyncIconKind kind : sync_kinds) {
          Canvas plain(size, size);
          art::draw_sync_icon(plain.renderer(), icon, kind, 0, art::ACCENT_GREEN);
          textured.clear();
          art::draw_sync_icon(textured.renderer(), icon, kind, 0, art::ACCENT_GREEN, nullptr, &sync_texture);
          check(same_pixels(plain, textured, tolerance), "textured sync icon is pixel identical to geometry @" + tag);
          icons_with_pixels += plain.count_not(icon, PANEL) > 0 ? 1 : 0;
        }
      }
      check(icons_with_pixels == 4 * 7, "every textured icon state draws pixels @" + tag);

      // Searching bypasses the texture (animated) and keeps the cached state.
      {
        Canvas plain(size, size);
        textured.clear();
        SDL_Texture* before = sync_texture.texture;
        art::draw_sync_icon(plain.renderer(), positions[0], art::SyncIconKind::Searching, 250, art::ACCENT_AMBER);
        art::draw_sync_icon(textured.renderer(), positions[0], art::SyncIconKind::Searching, 250, art::ACCENT_AMBER, nullptr, &sync_texture);
        check(same_pixels(plain, textured) && sync_texture.texture == before, "searching arc bypasses the texture @" + tag);
      }

      // Key changes rebuild the texture; the renderer state is restored after a build.
      {
        Canvas canvas(size, size);
        SDL_SetRenderDrawColor(canvas.renderer(), 11, 22, 33, 44);
        art::IconTextureCache cache;
        art::draw_loop_icon(canvas.renderer(), positions[0], art::LoopIconKind::Forward, art::LOOP_ACTIVE_COLOR, nullptr, &cache);
        Uint8 r = 0;
        Uint8 g = 0;
        Uint8 b = 0;
        Uint8 a = 0;
        SDL_GetRenderDrawColor(canvas.renderer(), &r, &g, &b, &a);
        SDL_BlendMode blend = SDL_BLENDMODE_NONE;
        SDL_GetRenderDrawBlendMode(canvas.renderer(), &blend);
        check(r == 11 && g == 22 && b == 33 && a == 44 && blend == SDL_BLENDMODE_BLEND && SDL_GetRenderTarget(canvas.renderer()) == nullptr, "texture build restores the renderer state @" + tag);

        const int kind_before = cache.kind;
        art::draw_loop_icon(canvas.renderer(), positions[0], art::LoopIconKind::Backward, art::LOOP_ACTIVE_COLOR, nullptr, &cache);
        check(cache.kind != kind_before && cache.texture != nullptr, "texture rebuilt for another state @" + tag);
        art::draw_loop_icon(canvas.renderer(), positions[0], art::LoopIconKind::Backward, art::LOOP_OFF_COLOR, nullptr, &cache);
        check(cache.color.r == art::LOOP_OFF_COLOR.r, "texture rebuilt for another colour @" + tag);
        SDL_Rect bigger = positions[0];
        bigger.w += 2;
        bigger.h += 2;
        art::draw_loop_icon(canvas.renderer(), bigger, art::LoopIconKind::Backward, art::LOOP_OFF_COLOR, nullptr, &cache);
        check(cache.width == bigger.w && cache.height == bigger.h, "texture rebuilt for another size @" + tag);

        // A translucent colour is not eligible: drawn as geometry, texture left alone.
        SDL_Texture* kept = cache.texture;
        const SDL_Color translucent{art::LOOP_ACTIVE_COLOR.r, art::LOOP_ACTIVE_COLOR.g, art::LOOP_ACTIVE_COLOR.b, 128};
        art::draw_loop_icon(canvas.renderer(), bigger, art::LoopIconKind::Backward, translucent, nullptr, &cache);
        check(cache.texture == kept, "translucent icon bypasses the texture @" + tag);

        // prepare_*: builds the texture without drawing anything, the later draw reuses it.
        cache.release();
        canvas.clear();
        check(art::prepare_loop_icon_texture(canvas.renderer(), positions[0], art::LoopIconKind::PingPong, art::LOOP_ACTIVE_COLOR, &cache) && cache.texture != nullptr, "prepare builds the texture @" + tag);
        check(canvas.count_not(SDL_Rect{0, 0, size, size}, PANEL) == 0, "prepare draws nothing @" + tag);
        SDL_Texture* prepared = cache.texture;
        art::draw_loop_icon(canvas.renderer(), positions[0], art::LoopIconKind::PingPong, art::LOOP_ACTIVE_COLOR, nullptr, &cache);
        check(cache.texture == prepared && canvas.count_not(positions[0], PANEL) > 0, "draw reuses the prepared texture @" + tag);
        check(!art::prepare_sync_icon_texture(canvas.renderer(), positions[0], art::SyncIconKind::Searching, art::ACCENT_AMBER, &cache), "prepare refuses the animated state @" + tag);

        cache.release();
        check(cache.texture == nullptr, "release clears the texture @" + tag);
      }
      loop_texture.release();
      sync_texture.release();
    }

    TTF_CloseFont(font);
  }

  if (failures != 0) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("transport button art: ok\n");
  return EXIT_SUCCESS;
}
