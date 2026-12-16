#include "transport_button_art.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace transport_button_art {
namespace {

constexpr float PI = 3.14159265358979323846F;

// Collects thick round-capped polylines and discs and submits them as one SDL_RenderGeometry call.
class GeometryBatch {
 public:
  GeometryBatch(const SDL_Rect& box, const SDL_Color& color) : x_(static_cast<float>(box.x)), y_(static_cast<float>(box.y)), k_(static_cast<float>(box.w) / 24.0F), color_(color) {
    thickness_ = std::max(1.6F, 2.0F * k_);
  }

  float thickness() const { return thickness_; }

  // Points are given in the 24x24 design space.
  void polyline(const std::vector<SDL_FPoint>& points24) {
    std::vector<SDL_FPoint> points;
    points.reserve(points24.size());
    for (const SDL_FPoint& p : points24) {
      points.push_back(SDL_FPoint{x_ + p.x * k_, y_ + p.y * k_});
    }
    const float half = thickness_ * 0.5F;
    for (size_t i = 0; i < points.size(); ++i) {
      disc_px(points[i].x, points[i].y, half);
      if (i + 1 < points.size()) {
        segment_px(points[i], points[i + 1], half);
      }
    }
  }

  void line(const float x0, const float y0, const float x1, const float y1) { polyline({SDL_FPoint{x0, y0}, SDL_FPoint{x1, y1}}); }

  void dot(const float cx, const float cy, const float radius24) { disc_px(x_ + cx * k_, y_ + cy * k_, std::max(radius24 * k_, thickness_ * 0.5F)); }

  void flush(SDL_Renderer* renderer) {
    if (!vertices_.empty() && !indices_.empty()) {
      SDL_RenderGeometry(renderer, nullptr, vertices_.data(), static_cast<int>(vertices_.size()), indices_.data(), static_cast<int>(indices_.size()));
    }
  }

  // Draws the batch, keeping its geometry in cache (when given) for the next identical icon.
  void flush(SDL_Renderer* renderer, IconGeometryCache* cache, const int kind, const SDL_Rect& rect, const SDL_Color& color) {
    if (cache == nullptr) {
      flush(renderer);
      return;
    }
    cache->vertices.swap(vertices_);
    cache->indices.swap(indices_);
    cache->kind = kind;
    cache->rect = rect;
    cache->color = color;
    cache->valid = true;
    draw_cached(renderer, *cache);
  }

  static void draw_cached(SDL_Renderer* renderer, const IconGeometryCache& cache) {
    if (!cache.vertices.empty() && !cache.indices.empty()) {
      SDL_RenderGeometry(renderer, nullptr, cache.vertices.data(), static_cast<int>(cache.vertices.size()), cache.indices.data(), static_cast<int>(cache.indices.size()));
    }
  }

  static bool draw_if_cached(SDL_Renderer* renderer, const IconGeometryCache* cache, const int kind, const SDL_Rect& rect, const SDL_Color& color) {
    if (cache == nullptr || !cache->valid || cache->kind != kind || !SDL_RectEquals(&cache->rect, &rect) || cache->color.r != color.r || cache->color.g != color.g || cache->color.b != color.b ||
        cache->color.a != color.a) {
      return false;
    }
    draw_cached(renderer, *cache);
    return true;
  }

 private:
  int push_vertex(const float x, const float y) {
    SDL_Vertex vertex;
    vertex.position = SDL_FPoint{x, y};
    vertex.color = color_;
    vertex.tex_coord = SDL_FPoint{0.0F, 0.0F};
    vertices_.push_back(vertex);
    return static_cast<int>(vertices_.size()) - 1;
  }

  void segment_px(const SDL_FPoint a, const SDL_FPoint b, const float half) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-4F) {
      return;
    }
    const float nx = -dy / len * half;
    const float ny = dx / len * half;
    const int i0 = push_vertex(a.x + nx, a.y + ny);
    const int i1 = push_vertex(a.x - nx, a.y - ny);
    const int i2 = push_vertex(b.x + nx, b.y + ny);
    const int i3 = push_vertex(b.x - nx, b.y - ny);
    for (const int index : {i0, i1, i2, i2, i1, i3}) {
      indices_.push_back(index);
    }
  }

  void disc_px(const float cx, const float cy, const float radius) {
    constexpr int SIDES = 12;
    const int center = push_vertex(cx, cy);
    int first = -1;
    int previous = -1;
    for (int i = 0; i < SIDES; ++i) {
      const float angle = 2.0F * PI * static_cast<float>(i) / static_cast<float>(SIDES);
      const int v = push_vertex(cx + std::cos(angle) * radius, cy + std::sin(angle) * radius);
      if (first < 0) {
        first = v;
      }
      if (previous >= 0) {
        indices_.push_back(center);
        indices_.push_back(previous);
        indices_.push_back(v);
      }
      previous = v;
    }
    indices_.push_back(center);
    indices_.push_back(previous);
    indices_.push_back(first);
  }

  float x_;
  float y_;
  float k_;
  float thickness_;
  SDL_Color color_;
  std::vector<SDL_Vertex> vertices_;
  std::vector<int> indices_;
};

// Appends an arc (screen coordinates, y down, angles in degrees, increasing = clockwise) to a polyline.
void append_arc(std::vector<SDL_FPoint>& points, const float cx, const float cy, const float radius, const float from_deg, const float to_deg) {
  const float span = to_deg - from_deg;
  const int steps = std::max(4, static_cast<int>(std::ceil(std::fabs(span) / 10.0F)));
  for (int i = 0; i <= steps; ++i) {
    const float angle = (from_deg + span * static_cast<float>(i) / static_cast<float>(steps)) * PI / 180.0F;
    points.push_back(SDL_FPoint{cx + std::cos(angle) * radius, cy + std::sin(angle) * radius});
  }
}

// M17 7 a4 4 0 0 1 4 4 v2 a4 4 0 0 1 -4 4 H7 a4 4 0 0 1 -4 -4 v-2 a4 4 0 0 1 4 -4 h7
std::vector<SDL_FPoint> loop_body_points(const bool mirrored) {
  std::vector<SDL_FPoint> points;
  append_arc(points, 17.0F, 11.0F, 4.0F, -90.0F, 0.0F);   // (17,7) -> (21,11)
  append_arc(points, 17.0F, 13.0F, 4.0F, 0.0F, 90.0F);    // (21,13) -> (17,17)
  append_arc(points, 7.0F, 13.0F, 4.0F, 90.0F, 180.0F);   // (7,17) -> (3,13)
  append_arc(points, 7.0F, 11.0F, 4.0F, 180.0F, 270.0F);  // (3,11) -> (7,7)
  points.push_back(SDL_FPoint{14.0F, 7.0F});
  if (mirrored) {
    for (SDL_FPoint& p : points) {
      p.x = 24.0F - p.x;
    }
  }
  return points;
}

}  // namespace

ContentMetrics content_metrics(const int button_h, const float scale) {
  ContentMetrics metrics;
  metrics.icon_size = std::max(14, static_cast<int>(std::lround(static_cast<float>(button_h) * 0.70F)));
  metrics.pad = std::max(6, static_cast<int>(std::lround(8.0F * scale)));
  metrics.gap = std::max(4, static_cast<int>(std::lround(5.0F * scale)));
  return metrics;
}

int button_width(const ContentMetrics& metrics, const int text_w) {
  return metrics.pad * 2 + metrics.icon_size + metrics.gap + text_w;
}

ContentLayout layout_content(const SDL_Rect& button, const ContentMetrics& metrics, const int press_offset) {
  ContentLayout layout;
  layout.icon = SDL_Rect{button.x + metrics.pad + press_offset, button.y + (button.h - metrics.icon_size) / 2 + press_offset, metrics.icon_size, metrics.icon_size};
  layout.text_x = layout.icon.x + metrics.icon_size + metrics.gap;
  return layout;
}

ButtonStyle loop_style(const LoopIconKind kind, const SDL_Color& normal_border) {
  ButtonStyle style{normal_border, false, LOOP_OFF_COLOR, LOOP_OFF_COLOR};
  style.border.a = 210;
  if (kind != LoopIconKind::Off) {
    style.border = ACCENT_GREEN;
    style.icon = LOOP_ACTIVE_COLOR;
    style.text = LOOP_ACTIVE_COLOR;
  }
  return style;
}

ButtonStyle sync_style(const SyncIconKind kind, const SDL_Color& normal_border) {
  ButtonStyle style{normal_border, false, SYNC_IDLE_COLOR, SYNC_IDLE_COLOR};
  style.border.a = 210;
  switch (kind) {
    case SyncIconKind::Searching:
      style.border = ACCENT_AMBER;
      style.dashed_border = true;
      style.icon = ACCENT_AMBER;
      style.text = AMBER_TEXT;
      break;
    case SyncIconKind::Applied:
      style.border = ACCENT_GREEN;
      style.icon = ACCENT_GREEN;
      style.text = LOOP_ACTIVE_COLOR;
      break;
    case SyncIconKind::NoMatch:
      style.border = ACCENT_ORANGE;
      style.icon = ACCENT_ORANGE;
      style.text = ORANGE_TEXT;
      break;
    case SyncIconKind::Idle:
      break;
  }
  return style;
}

void draw_button_border(SDL_Renderer* renderer, const SDL_Rect& rect, const ButtonStyle& style, const float scale) {
  if (style.dashed_border) {
    draw_dashed_rect(renderer, rect, std::max(3, static_cast<int>(std::lround(4.0F * scale))), std::max(2, static_cast<int>(std::lround(3.0F * scale))), style.border);
  } else {
    SDL_SetRenderDrawColor(renderer, style.border.r, style.border.g, style.border.b, style.border.a);
    SDL_RenderDrawRect(renderer, &rect);
  }
}

namespace {

void draw_loop_geometry(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const LoopIconKind kind, const SDL_Color& color, IconGeometryCache* cache) {
  if (GeometryBatch::draw_if_cached(renderer, cache, static_cast<int>(kind), icon_rect, color)) {
    return;
  }
  GeometryBatch batch(icon_rect, color);
  switch (kind) {
    case LoopIconKind::Off:
    case LoopIconKind::Forward:
      batch.polyline(loop_body_points(false));
      batch.polyline({SDL_FPoint{11.0F, 4.0F}, SDL_FPoint{14.0F, 7.0F}, SDL_FPoint{11.0F, 10.0F}});
      break;
    case LoopIconKind::Backward:
      batch.polyline(loop_body_points(true));
      batch.polyline({SDL_FPoint{13.0F, 4.0F}, SDL_FPoint{10.0F, 7.0F}, SDL_FPoint{13.0F, 10.0F}});
      break;
    case LoopIconKind::PingPong:
      batch.line(4.0F, 6.0F, 4.0F, 18.0F);
      batch.line(20.0F, 6.0F, 20.0F, 18.0F);
      batch.line(7.0F, 12.0F, 17.0F, 12.0F);
      batch.polyline({SDL_FPoint{10.0F, 9.0F}, SDL_FPoint{7.0F, 12.0F}, SDL_FPoint{10.0F, 15.0F}});
      batch.polyline({SDL_FPoint{14.0F, 9.0F}, SDL_FPoint{17.0F, 12.0F}, SDL_FPoint{14.0F, 15.0F}});
      break;
  }
  batch.flush(renderer, cache, static_cast<int>(kind), icon_rect, color);
}

void draw_sync_geometry(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const SyncIconKind kind, const uint32_t ticks, const SDL_Color& color, IconGeometryCache* cache) {
  // The Searching arc turns with ticks: never cached.
  if (kind == SyncIconKind::Searching) {
    cache = nullptr;
  }
  if (GeometryBatch::draw_if_cached(renderer, cache, static_cast<int>(kind), icon_rect, color)) {
    return;
  }
  GeometryBatch batch(icon_rect, color);
  switch (kind) {
    case SyncIconKind::Idle:
      // M12 3 v18 drawn as dashes (2 on, 3 off), plus two arrows converging on it.
      for (float y = 3.0F; y < 21.0F; y += 5.0F) {
        batch.line(12.0F, y, 12.0F, std::min(y + 2.0F, 21.0F));
      }
      batch.line(3.0F, 12.0F, 9.0F, 12.0F);
      batch.polyline({SDL_FPoint{6.5F, 9.0F}, SDL_FPoint{9.0F, 12.0F}, SDL_FPoint{6.5F, 15.0F}});
      batch.line(21.0F, 12.0F, 15.0F, 12.0F);
      batch.polyline({SDL_FPoint{17.5F, 9.0F}, SDL_FPoint{15.0F, 12.0F}, SDL_FPoint{17.5F, 15.0F}});
      break;
    case SyncIconKind::Searching: {
      // 270 degree arc, one turn per second.
      const float start = static_cast<float>(ticks % 1000U) * 0.36F;
      std::vector<SDL_FPoint> arc;
      append_arc(arc, 12.0F, 12.0F, 8.0F, start, start + 270.0F);
      batch.polyline(arc);
      break;
    }
    case SyncIconKind::Applied:
      batch.polyline({SDL_FPoint{5.0F, 12.5F}, SDL_FPoint{9.5F, 17.0F}, SDL_FPoint{19.0F, 7.0F}});
      break;
    case SyncIconKind::NoMatch:
      batch.line(12.0F, 4.0F, 12.0F, 14.0F);
      batch.dot(12.0F, 19.0F, 1.3F);
      break;
  }
  batch.flush(renderer, cache, static_cast<int>(kind), icon_rect, color);
}

// Makes sure the cache holds the texture of this icon state (builds it on a miss); false when the texture path is not
// usable (translucent colour, empty box, no cache, creation failure).
template <typename DrawFn>
bool ensure_icon_texture(SDL_Renderer* renderer, IconTextureCache* texture_cache, const SDL_Rect& icon_rect, const int kind, const SDL_Color& color, const DrawFn& draw_geometry) {
  if (texture_cache == nullptr || color.a != 255 || icon_rect.w <= 0 || icon_rect.h <= 0) {
    return false;
  }

  const bool hit = texture_cache->texture != nullptr && texture_cache->renderer == renderer && texture_cache->kind == kind && texture_cache->width == icon_rect.w && texture_cache->height == icon_rect.h &&
                   texture_cache->color.r == color.r && texture_cache->color.g == color.g && texture_cache->color.b == color.b;
  if (!hit) {
    texture_cache->release();

    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, icon_rect.w, icon_rect.h);
    if (texture == nullptr) {
      return false;
    }
    if (SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND) != 0) {
      SDL_DestroyTexture(texture);
      return false;
    }

    SDL_Texture* previous_target = SDL_GetRenderTarget(renderer);
    SDL_BlendMode previous_blend = SDL_BLENDMODE_NONE;
    Uint8 previous_r = 0;
    Uint8 previous_g = 0;
    Uint8 previous_b = 0;
    Uint8 previous_a = 0;
    SDL_GetRenderDrawBlendMode(renderer, &previous_blend);
    SDL_GetRenderDrawColor(renderer, &previous_r, &previous_g, &previous_b, &previous_a);

    if (SDL_SetRenderTarget(renderer, texture) != 0) {
      SDL_DestroyTexture(texture);
      return false;
    }
    // Opaque geometry on a transparent target: every covered pixel is exactly the icon colour with alpha 255.
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
    draw_geometry(SDL_Rect{0, 0, icon_rect.w, icon_rect.h});
    SDL_SetRenderTarget(renderer, previous_target);
    SDL_SetRenderDrawBlendMode(renderer, previous_blend);
    SDL_SetRenderDrawColor(renderer, previous_r, previous_g, previous_b, previous_a);

    texture_cache->texture = texture;
    texture_cache->renderer = renderer;
    texture_cache->kind = kind;
    texture_cache->width = icon_rect.w;
    texture_cache->height = icon_rect.h;
    texture_cache->color = color;
  }

  return true;
}

// Draws the icon through its texture; returns false when the texture path is not usable (caller draws the geometry).
template <typename DrawFn>
bool draw_through_texture(SDL_Renderer* renderer, IconTextureCache* texture_cache, const SDL_Rect& icon_rect, const int kind, const SDL_Color& color, const DrawFn& draw_geometry) {
  return ensure_icon_texture(renderer, texture_cache, icon_rect, kind, color, draw_geometry) && SDL_RenderCopy(renderer, texture_cache->texture, nullptr, &icon_rect) == 0;
}

}  // namespace

void IconTextureCache::release() {
  if (texture != nullptr) {
    SDL_DestroyTexture(texture);
  }
  texture = nullptr;
  renderer = nullptr;
  kind = -1;
  width = 0;
  height = 0;
}

void draw_loop_icon(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const LoopIconKind kind, const SDL_Color& color, IconGeometryCache* cache, IconTextureCache* texture_cache) {
  if (draw_through_texture(renderer, texture_cache, icon_rect, static_cast<int>(kind), color, [&](const SDL_Rect& rect) { draw_loop_geometry(renderer, rect, kind, color, nullptr); })) {
    return;
  }
  draw_loop_geometry(renderer, icon_rect, kind, color, cache);
}

bool prepare_loop_icon_texture(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const LoopIconKind kind, const SDL_Color& color, IconTextureCache* texture_cache) {
  return ensure_icon_texture(renderer, texture_cache, icon_rect, static_cast<int>(kind), color, [&](const SDL_Rect& rect) { draw_loop_geometry(renderer, rect, kind, color, nullptr); });
}

bool prepare_sync_icon_texture(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const SyncIconKind kind, const SDL_Color& color, IconTextureCache* texture_cache) {
  return kind != SyncIconKind::Searching && ensure_icon_texture(renderer, texture_cache, icon_rect, static_cast<int>(kind), color, [&](const SDL_Rect& rect) { draw_sync_geometry(renderer, rect, kind, 0, color, nullptr); });
}

void draw_sync_icon(SDL_Renderer* renderer, const SDL_Rect& icon_rect, const SyncIconKind kind, const uint32_t ticks, const SDL_Color& color, IconGeometryCache* cache, IconTextureCache* texture_cache) {
  // The Searching arc turns with ticks: never textured.
  if (kind != SyncIconKind::Searching && draw_through_texture(renderer, texture_cache, icon_rect, static_cast<int>(kind), color, [&](const SDL_Rect& rect) { draw_sync_geometry(renderer, rect, kind, ticks, color, nullptr); })) {
    return;
  }
  draw_sync_geometry(renderer, icon_rect, kind, ticks, color, cache);
}

void draw_dashed_rect(SDL_Renderer* renderer, const SDL_Rect& rect, const int dash, const int gap, const SDL_Color& color) {
  if (rect.w < 2 || rect.h < 2) {
    return;
  }
  const int step = std::max(2, dash + gap);
  const int dash_len = std::max(1, dash);
  SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);

  const int x0 = rect.x;
  const int y0 = rect.y;
  const int x1 = rect.x + rect.w - 1;
  const int y1 = rect.y + rect.h - 1;
  for (int x = x0; x <= x1; x += step) {
    const int end = std::min(x + dash_len - 1, x1);
    SDL_RenderDrawLine(renderer, x, y0, end, y0);
    SDL_RenderDrawLine(renderer, x, y1, end, y1);
  }
  for (int y = y0; y <= y1; y += step) {
    const int end = std::min(y + dash_len - 1, y1);
    SDL_RenderDrawLine(renderer, x0, y, x0, end);
    SDL_RenderDrawLine(renderer, x1, y, x1, end);
  }
}

}  // namespace transport_button_art
