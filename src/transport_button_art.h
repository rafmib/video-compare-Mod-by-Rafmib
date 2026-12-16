#pragma once
#include <SDL2/SDL.h>
#include <cstdint>
#include <vector>

// Drawing helpers for the two "icon + label" buttons of the transport bar (Loop and Auto sync).
// Icons are the 24x24 stroke paths chosen for the design, drawn with SDL_RenderGeometry (round caps, round joins,
// arcs as short polylines). Every colour passed to these functions MUST carry its real alpha (255 for opaque):
// SDL_RenderGeometry uses the vertex colour alpha, unlike the lines drawn with SDL_SetRenderDrawColor.
namespace transport_button_art {

enum class LoopIconKind { Off, Forward, Backward, PingPong };
enum class SyncIconKind { Idle, Searching, Applied, NoMatch };

// Palette (alpha 255, ready for geometry). Use text_color() for SDL_ttf text.
constexpr SDL_Color LOOP_OFF_COLOR{125, 133, 140, 255};     // muted grey #7D858C
constexpr SDL_Color LOOP_ACTIVE_COLOR{205, 230, 210, 255};  // light green icon and label
constexpr SDL_Color ACCENT_GREEN{107, 210, 132, 255};       // #6BD284 (same as the transport progress colour)
constexpr SDL_Color ACCENT_AMBER{224, 166, 58, 255};        // #E0A63A
constexpr SDL_Color AMBER_TEXT{240, 212, 156, 255};         // #F0D49C
constexpr SDL_Color ACCENT_ORANGE{217, 118, 79, 255};       // #D9764F
constexpr SDL_Color ORANGE_TEXT{242, 185, 162, 255};        // #F2B9A2
constexpr SDL_Color SYNC_IDLE_COLOR{172, 176, 180, 255};

// SDL_ttf blended text is created with alpha 0 elsewhere in the transport bar; keep the same convention.
inline SDL_Color text_color(const SDL_Color& color) {
  return SDL_Color{color.r, color.g, color.b, 0};
}

// Sizing of "icon + gap + label" content inside a button of height button_h.
struct ContentMetrics {
  int icon_size;
  int pad;
  int gap;
};

ContentMetrics content_metrics(int button_h, float scale);
int button_width(const ContentMetrics& metrics, int text_w);

struct ContentLayout {
  SDL_Rect icon;  // square icon box
  int text_x;     // left edge of the label
};
ContentLayout layout_content(const SDL_Rect& button, const ContentMetrics& metrics, int press_offset);

// Colours and border of the button for each state (shared by the transport bar and the PNG preview test).
struct ButtonStyle {
  SDL_Color border;  // alpha 210 for the normal border, 255 for an accent border
  bool dashed_border;
  SDL_Color icon;  // alpha 255 (vertex colour)
  SDL_Color text;  // label colour, alpha 255: pass through text_color() for SDL_ttf
};
ButtonStyle loop_style(LoopIconKind kind, const SDL_Color& normal_border);
ButtonStyle sync_style(SyncIconKind kind, const SDL_Color& normal_border);
// Draws the 1 px border (dashed when the style asks for it).
void draw_button_border(SDL_Renderer* renderer, const SDL_Rect& rect, const ButtonStyle& style, float scale);

// Geometry of the last icon drawn by one button, reused while kind, box and colour stay the same, so an
// unchanged icon costs one SDL_RenderGeometry call per refresh (no trigonometry, no allocation).
struct IconGeometryCache {
  bool valid{false};
  int kind{-1};
  SDL_Rect rect{0, 0, 0, 0};
  SDL_Color color{0, 0, 0, 0};
  std::vector<SDL_Vertex> vertices;
  std::vector<int> indices;
};

// One static icon state rendered once into a render-target texture (icon box size, transparent background), so an
// unchanged icon costs a single SDL_RenderCopy per refresh instead of submitting its ~780 vertices. Keyed by renderer,
// state, box size and colour (not the box position); it is rebuilt when any of them changes and must be released
// (release()) before its renderer is destroyed, on SDL_RENDER_TARGETS_RESET / SDL_RENDER_DEVICE_RESET and when the
// UI scale or fonts change. Only icons with an opaque colour (alpha 255) go through it, which makes the texture pixel
// identical to drawing the geometry directly; the animated Searching arc is never textured. No destructor on purpose
// (the texture belongs to the renderer).
struct IconTextureCache {
  SDL_Texture* texture{nullptr};
  SDL_Renderer* renderer{nullptr};
  int kind{-1};
  int width{0};
  int height{0};
  SDL_Color color{0, 0, 0, 0};

  void release();
};

// cache and texture_cache may be nullptr. With a texture_cache the geometry cache is only used when the texture path
// is not eligible (translucent colour, animated state, texture creation failure).
void draw_loop_icon(SDL_Renderer* renderer, const SDL_Rect& icon_rect, LoopIconKind kind, const SDL_Color& color, IconGeometryCache* cache = nullptr, IconTextureCache* texture_cache = nullptr);
// ticks (SDL_GetTicks) only drives the rotation of the Searching arc; that animated state is never cached.
void draw_sync_icon(SDL_Renderer* renderer, const SDL_Rect& icon_rect, SyncIconKind kind, uint32_t ticks, const SDL_Color& color, IconGeometryCache* cache = nullptr, IconTextureCache* texture_cache = nullptr);
// Builds the texture of an icon state without drawing it (nothing is queued for the frame). Building a texture switches the
// render target, which makes SDL execute every command queued so far: do it while the queue is empty (start of a
// refresh), so that the later draw only costs a SDL_RenderCopy. Returns whether a texture is ready.
bool prepare_loop_icon_texture(SDL_Renderer* renderer, const SDL_Rect& icon_rect, LoopIconKind kind, const SDL_Color& color, IconTextureCache* texture_cache);
bool prepare_sync_icon_texture(SDL_Renderer* renderer, const SDL_Rect& icon_rect, SyncIconKind kind, const SDL_Color& color, IconTextureCache* texture_cache);
// 1 px dashed outline (used as the border while Auto sync is searching).
void draw_dashed_rect(SDL_Renderer* renderer, const SDL_Rect& rect, int dash, int gap, const SDL_Color& color);

}  // namespace transport_button_art
