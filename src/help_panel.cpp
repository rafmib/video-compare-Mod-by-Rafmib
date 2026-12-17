#include "help_panel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "controls.h"
#include "dialog_palette.h"
#include "font_selection.h"

using namespace dialog_palette;

namespace {

constexpr int PANEL_W = 900;  // logical pixels, as the settings dialog
constexpr int PANEL_H = 620;
constexpr int HEADER_H = 48;
constexpr int TAB_COLUMN_W = 190;
constexpr int FOOTER_H = 44;
constexpr int SCREEN_MARGIN = 24;  // pixels, not scaled
constexpr int TAB_H = 36;
constexpr int SIDE_PAD = 28;
constexpr int ROW_PAD = 7;
constexpr int KEY_GAP = 5;     // between two keycaps, and around a separator
constexpr int KEY_COLUMN_GAP = 20;
constexpr int KEY_LINE_GAP = 4;
constexpr double MAX_KEY_COLUMN_SHARE = 0.44;

bool inside(const SDL_Rect& rect, int x, int y) {
  return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

}  // namespace

HelpPanel::HelpPanel(SDL_Renderer* renderer, const FontSelection& font_selection) : renderer_{renderer}, font_selection_{font_selection} {
  for (TTF_Font*& f : fonts_) {
    f = nullptr;
  }
}

HelpPanel::~HelpPanel() {
  release_textures();
  for (TTF_Font*& f : fonts_) {
    if (f != nullptr) {
      TTF_CloseFont(f);
      f = nullptr;
    }
  }
}

void HelpPanel::open() {
  open_ = true;
  scroll_ = 0;
  layout_valid_ = false;
}

void HelpPanel::close() {
  open_ = false;
}

void HelpPanel::set_scale(float scale) {
  scale_ = std::max(1.0F, scale);
}

void HelpPanel::set_font_selection(const FontSelection& font_selection) {
  font_selection_ = font_selection;
  font_scale_built_ = 0.0F;  // rebuild_fonts() reopens every font at the next layout
  clear_text_cache();
}

void HelpPanel::release_textures() {
  clear_text_cache();
}

void HelpPanel::clear_text_cache() {
  for (auto& entry : text_cache_) {
    if (entry.second.texture != nullptr) {
      SDL_DestroyTexture(entry.second.texture);
    }
  }
  text_cache_.clear();
}

int HelpPanel::tab_count() const {
  return std::min(static_cast<int>(get_control_sections().size()), HELP_PANEL_MAX_TABS);
}

void HelpPanel::select_tab(int index) {
  index = std::max(0, std::min(index, tab_count() - 1));
  if (index != tab_) {
    tab_ = index;
    scroll_ = 0;
    layout_valid_ = false;
  }
}

int HelpPanel::px(double logical) const {
  return static_cast<int>(std::lround(logical * layout_.scale));
}

void HelpPanel::rebuild_fonts(float scale) {
  if (std::abs(scale - font_scale_built_) < 0.001F && fonts_[0] != nullptr) {
    return;
  }
  const double sizes[static_cast<size_t>(Role::Count)] = {16.0, 13.0, 12.0, 11.0, 10.0, 11.0};
  const FontWeight weights[static_cast<size_t>(Role::Count)] = {FontWeight::SemiBold, FontWeight::SemiBold, FontWeight::Regular, FontWeight::Regular, FontWeight::SemiBold, FontWeight::SemiBold};
  TTF_Font* fresh[static_cast<size_t>(Role::Count)];
  for (size_t i = 0; i < static_cast<size_t>(Role::Count); ++i) {
    try {
      fresh[i] = open_interface_font_at_size(font_selection_, std::max(8, static_cast<int>(std::lround(sizes[i] * scale))), weights[i], "help text");
    } catch (...) {
      for (size_t j = 0; j < i; ++j) {
        TTF_CloseFont(fresh[j]);
      }
      throw;
    }
  }
  clear_text_cache();
  for (size_t i = 0; i < static_cast<size_t>(Role::Count); ++i) {
    if (fonts_[i] != nullptr) {
      TTF_CloseFont(fonts_[i]);
    }
    fonts_[i] = fresh[i];
  }
  font_scale_built_ = scale;
  ++font_generation_;
}

int HelpPanel::text_width(Role role, const std::string& text) {
  int w = 0;
  int h = 0;
  if (font(role) != nullptr && !text.empty()) {
    TTF_SizeUTF8(font(role), text.c_str(), &w, &h);
  }
  return w;
}

std::string HelpPanel::fit_text(Role role, const std::string& text, int max_width) {
  if (max_width <= 0 || text_width(role, text) <= max_width) {
    return text;
  }
  std::string cut = text;
  while (!cut.empty()) {
    size_t last = cut.size() - 1;
    while (last > 0 && (static_cast<unsigned char>(cut[last]) & 0xC0) == 0x80) {
      --last;
    }
    cut.erase(last);
    if (text_width(role, cut + "...") <= max_width) {
      return cut + "...";
    }
  }
  return "";
}

// Greedy word wrap. A single word wider than the room stays on its own line (draw_text shortens it).
std::vector<std::string> HelpPanel::wrap_text(Role role, const std::string& text, int max_width) {
  std::vector<std::string> lines;
  std::string line;
  size_t at = 0;
  while (at <= text.size()) {
    size_t space = text.find(' ', at);
    if (space == std::string::npos) {
      space = text.size();
    }
    const std::string word = text.substr(at, space - at);
    at = space + 1;
    if (word.empty()) {
      continue;
    }
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (!line.empty() && text_width(role, candidate) > max_width) {
      lines.push_back(line);
      line = word;
    } else {
      line = candidate;
    }
  }
  if (!line.empty()) {
    lines.push_back(line);
  }
  if (lines.empty()) {
    lines.push_back("");
  }
  return lines;
}

int HelpPanel::draw_text(Role role, const std::string& raw_text, int x, int y, SDL_Color color, int max_width) {
  const std::string text = fit_text(role, raw_text, max_width);
  if (text.empty() || font(role) == nullptr) {
    return 0;
  }
  char key[64];
  std::snprintf(key, sizeof(key), "%d|%02x%02x%02x|", static_cast<int>(role), color.r, color.g, color.b);
  const std::string cache_key = std::string(key) + text;
  auto it = text_cache_.find(cache_key);
  if (it == text_cache_.end()) {
    SDL_Surface* surface = TTF_RenderUTF8_Blended(font(role), text.c_str(), color);
    if (surface == nullptr) {
      return 0;
    }
    CachedText cached;
    cached.texture = SDL_CreateTextureFromSurface(renderer_, surface);
    cached.w = surface->w;
    cached.h = surface->h;
    SDL_FreeSurface(surface);
    if (cached.texture == nullptr) {
      return 0;
    }
    SDL_SetTextureBlendMode(cached.texture, SDL_BLENDMODE_BLEND);
    if (text_cache_.size() > 600) {
      clear_text_cache();
    }
    it = text_cache_.emplace(cache_key, cached).first;
  }
  const SDL_Rect dst{x, y, it->second.w, it->second.h};
  SDL_RenderCopy(renderer_, it->second.texture, nullptr, &dst);
  return it->second.w;
}

void HelpPanel::draw_text_centered(Role role, const std::string& text, const SDL_Rect& rect, SDL_Color color) {
  if (font(role) == nullptr) {
    return;
  }
  const int w = text_width(role, text);
  const int h = TTF_FontHeight(font(role));
  draw_text(role, text, rect.x + (rect.w - w) / 2, rect.y + (rect.h - h) / 2, color, rect.w);
}

void HelpPanel::fill(const SDL_Rect& rect, SDL_Color color) {
  SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
  SDL_RenderFillRect(renderer_, &rect);
}

void HelpPanel::outline(const SDL_Rect& rect, SDL_Color color) {
  SDL_SetRenderDrawColor(renderer_, color.r, color.g, color.b, color.a);
  SDL_RenderDrawRect(renderer_, &rect);
}

// A keycap: a raised face with a thicker bottom edge.
void HelpPanel::draw_keycap(const SDL_Rect& rect, const std::string& text) {
  fill(rect, TAB_SELECTED_COLOR);
  outline(rect, CHOICE_BORDER_COLOR);
  const int edge = std::max(2, px(2));
  fill({rect.x + 1, rect.y + rect.h - edge, rect.w - 2, edge - 1}, CHOICE_BORDER_COLOR);
  const SDL_Rect face{rect.x, rect.y, rect.w, rect.h - edge / 2};
  draw_text_centered(Role::Key, text, face, LABEL_COLOR);
}

// ---- Layout ----

float HelpPanel::effective_scale() {
  compute_layout();
  return layout_.scale;
}

SDL_Rect HelpPanel::panel_rect() {
  compute_layout();
  return layout_.panel;
}

SDL_Rect HelpPanel::content_rect() {
  compute_layout();
  return layout_.content;
}

SDL_Rect HelpPanel::tab_rect(int index) {
  compute_layout();
  return layout_.tabs[std::max(0, std::min(index, HELP_PANEL_MAX_TABS - 1))];
}

SDL_Rect HelpPanel::close_cross_rect() {
  compute_layout();
  return layout_.close_cross;
}

SDL_Rect HelpPanel::close_button_rect() {
  compute_layout();
  return layout_.close_button;
}

int HelpPanel::max_scroll() {
  compute_layout();
  return std::max(0, layout_.content_height - layout_.content.h);
}

void HelpPanel::clamp_scroll() {
  scroll_ = std::max(0, std::min(scroll_, std::max(0, layout_.content_height - layout_.content.h)));
}

void HelpPanel::scroll_by(int pixels) {
  compute_layout();
  scroll_ += pixels;
  clamp_scroll();
}

// Places the keycaps of one row in the key column (several alternatives wrap there) and wraps the description.
void HelpPanel::layout_row(Row* row, const std::string& key, const std::string& description, int key_column_w) {
  Layout& L = layout_;
  const int cap_h = TTF_FontHeight(font(Role::Key)) + px(6);
  const int gap = px(KEY_GAP);
  const int desc_line_h = TTF_FontHeight(font(Role::Body)) + px(2);
  const int unit = std::max(desc_line_h, cap_h);

  // One group per alternative; a group is never split, a new alternative that does not fit starts a new line.
  int line = 0;
  int x = 0;
  const std::vector<std::vector<std::string>> alternatives = parse_key_chips(key);
  for (size_t a = 0; a < alternatives.size(); ++a) {
    std::vector<Keycap> group;
    int group_w = 0;
    for (size_t k = 0; k < alternatives[a].size(); ++k) {
      if (k > 0) {
        Keycap plus;
        plus.text = "+";
        plus.is_separator = true;
        plus.rect = {0, 0, text_width(Role::Hint, "+"), cap_h};
        group_w += gap + plus.rect.w;
        group.push_back(plus);
      }
      Keycap cap;
      cap.text = alternatives[a][k];
      cap.rect = {0, 0, std::max(cap_h, text_width(Role::Key, cap.text) + 2 * px(7)), cap_h};
      group_w += (k > 0 ? gap : 0) + cap.rect.w;
      group.push_back(cap);
    }
    const bool separator_needed = a > 0;
    const int separator_w = separator_needed ? text_width(Role::Hint, "/") + 2 * gap : 0;
    if (a > 0 && x + separator_w + group_w > key_column_w) {
      ++line;
      x = 0;
    } else if (separator_needed) {
      Keycap slash;
      slash.text = "/";
      slash.is_separator = true;
      slash.rect = {x + gap, line * (cap_h + px(KEY_LINE_GAP)), text_width(Role::Hint, "/"), cap_h};
      row->keys.push_back(slash);
      x += separator_w;
    }
    int cx = x;
    for (size_t k = 0; k < group.size(); ++k) {
      Keycap cap = group[k];
      if (k > 0) {
        cx += gap;
      }
      cap.rect.x = cx;
      cap.rect.y = line * (cap_h + px(KEY_LINE_GAP));
      cx += cap.rect.w;
      row->keys.push_back(cap);
    }
    x = cx;
  }
  const int key_lines = line + 1;

  row->lines = wrap_text(Role::Body, description, L.desc_w);
  const int desc_lines = static_cast<int>(row->lines.size());
  const int keys_h = unit + (key_lines - 1) * (cap_h + px(KEY_LINE_GAP));
  const int text_h = unit + (desc_lines - 1) * desc_line_h;
  row->text_y = (unit - desc_line_h) / 2;
  // The caps of the first line are centred on the first line of text.
  for (Keycap& cap : row->keys) {
    cap.rect.y += (unit - cap_h) / 2;
  }
  row->h = std::max(keys_h, text_h) + 2 * px(ROW_PAD);
  L.line_step = desc_line_h;
}

void HelpPanel::compute_layout() {
  int window_w = 0;
  int window_h = 0;
  SDL_GetRendererOutputSize(renderer_, &window_w, &window_h);
  window_w = std::max(window_w, 1);
  window_h = std::max(window_h, 1);

  const float fit = std::min(static_cast<float>(window_w - 2 * SCREEN_MARGIN) / static_cast<float>(PANEL_W), static_cast<float>(window_h - 2 * SCREEN_MARGIN) / static_cast<float>(PANEL_H));
  const float scale = std::max(0.5F, std::min(scale_, fit));
  const unsigned long long key = (static_cast<unsigned long long>(window_w) << 44) ^ (static_cast<unsigned long long>(window_h) << 28) ^ (static_cast<unsigned long long>(std::lround(scale * 1000.0F)) << 12) ^
                                 (static_cast<unsigned long long>(tab_) << 8) ^ (font_generation_ << 1);
  if (layout_valid_ && key == layout_key_ && std::abs(scale - font_scale_built_) < 0.001F) {
    return;
  }

  Layout& L = layout_;
  L.window_w = window_w;
  L.window_h = window_h;
  L.scale = scale;
  rebuild_fonts(scale);
  // rebuild_fonts() may have changed the generation: the key is computed again with the fonts that are in use.
  const unsigned long long settled_key = (static_cast<unsigned long long>(window_w) << 44) ^ (static_cast<unsigned long long>(window_h) << 28) ^ (static_cast<unsigned long long>(std::lround(scale * 1000.0F)) << 12) ^
                                         (static_cast<unsigned long long>(tab_) << 8) ^ (font_generation_ << 1);

  const int panel_w = std::max(120, std::min(px(PANEL_W), window_w - 2 * SCREEN_MARGIN));
  const int panel_h = std::max(120, std::min(px(PANEL_H), window_h - 2 * SCREEN_MARGIN));
  L.panel = {(window_w - panel_w) / 2, (window_h - panel_h) / 2, panel_w, panel_h};
  L.header = {L.panel.x, L.panel.y, panel_w, px(HEADER_H)};
  const int cross = px(28);
  L.close_cross = {L.panel.x + panel_w - px(14) - cross, L.panel.y + (px(HEADER_H) - cross) / 2, cross, cross};
  L.footer = {L.panel.x, L.panel.y + panel_h - px(FOOTER_H), panel_w, px(FOOTER_H)};
  L.tab_column = {L.panel.x, L.panel.y + px(HEADER_H), px(TAB_COLUMN_W), panel_h - px(HEADER_H) - px(FOOTER_H)};
  for (int i = 0; i < HELP_PANEL_MAX_TABS; ++i) {
    L.tabs[i] = {L.tab_column.x, L.tab_column.y + px(8) + i * px(TAB_H), L.tab_column.w, px(TAB_H)};
  }
  L.content = {L.tab_column.x + L.tab_column.w, L.tab_column.y, panel_w - L.tab_column.w, L.tab_column.h};
  const int button_h = px(28);
  const int close_w = text_width(Role::Body, "Close (Esc)") + px(28);
  L.close_button = {L.panel.x + panel_w - px(20) - close_w, L.footer.y + (L.footer.h - button_h) / 2, close_w, button_h};

  // Content: the title of the group, its note, then one row per control. y is relative to the top of the content area.
  L.rows.clear();
  L.note_lines.clear();
  const std::vector<ControlSection>& sections = get_control_sections();
  const ControlSection& section = sections[static_cast<size_t>(std::max(0, std::min(tab_, static_cast<int>(sections.size()) - 1)))];
  const int x0 = L.content.x + px(SIDE_PAD);
  const int x1 = L.content.x + L.content.w - px(SIDE_PAD);
  const int table_w = x1 - x0;
  int y = px(16);
  L.title_y = y;
  y += TTF_FontHeight(font(Role::Title)) + px(6);
  if (!section.note.empty()) {
    L.note_lines = wrap_text(Role::Hint, section.note, table_w);
    L.note_y = y;
    y += static_cast<int>(L.note_lines.size()) * (TTF_FontHeight(font(Role::Hint)) + px(2)) + px(4);
  }
  y += px(6);

  // Key column: wide enough for the widest entry on one line, within a share of the table; the longest single alternative always fits.
  const int gap = px(KEY_GAP);
  const int cap_h = TTF_FontHeight(font(Role::Key)) + px(6);
  int widest_line = 0;
  int widest_group = 0;
  for (const ControlEntry& entry : section.entries) {
    int line_w = 0;
    const std::vector<std::vector<std::string>> alternatives = parse_key_chips(entry.key);
    for (size_t a = 0; a < alternatives.size(); ++a) {
      int group_w = 0;
      for (size_t k = 0; k < alternatives[a].size(); ++k) {
        group_w += (k > 0 ? gap + text_width(Role::Hint, "+") + gap : 0) + std::max(cap_h, text_width(Role::Key, alternatives[a][k]) + 2 * px(7));
      }
      widest_group = std::max(widest_group, group_w);
      line_w += (a > 0 ? text_width(Role::Hint, "/") + 2 * gap : 0) + group_w;
    }
    widest_line = std::max(widest_line, line_w);
  }
  const int key_column_w = std::max(widest_group, std::min(widest_line, static_cast<int>(table_w * MAX_KEY_COLUMN_SHARE)));
  L.keys_x = x0;
  L.desc_x = x0 + key_column_w + px(KEY_COLUMN_GAP);
  L.desc_w = std::max(px(80), x1 - L.desc_x);
  for (const ControlEntry& entry : section.entries) {
    Row row;
    layout_row(&row, entry.key, entry.description, key_column_w);
    row.y = y;
    y += row.h;
    L.rows.push_back(row);
  }
  L.content_height = y + px(12);
  layout_valid_ = true;
  layout_key_ = settled_key;
  clamp_scroll();
}

// ---- Drawing ----

void HelpPanel::render() {
  if (!open_ || renderer_ == nullptr) {
    return;
  }
  compute_layout();
  const Layout& L = layout_;

  SDL_BlendMode previous_blend = SDL_BLENDMODE_NONE;
  SDL_GetRenderDrawBlendMode(renderer_, &previous_blend);
  const SDL_bool had_clip = SDL_RenderIsClipEnabled(renderer_);
  SDL_Rect previous_clip{0, 0, 0, 0};
  if (had_clip == SDL_TRUE) {
    SDL_RenderGetClipRect(renderer_, &previous_clip);
  }
  SDL_RenderSetClipRect(renderer_, nullptr);
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

  fill({0, 0, L.window_w, L.window_h}, OVERLAY_COLOR);
  fill(L.panel, PANEL_COLOR);

  // header
  fill(L.header, HEADER_COLOR);
  fill({L.header.x, L.header.y + L.header.h - 1, L.header.w, 1}, PANEL_BORDER_COLOR);
  {
    const int h = TTF_FontHeight(font(Role::Title));
    draw_text(Role::Title, "Keyboard and mouse controls", L.header.x + px(20), L.header.y + (L.header.h - h) / 2, LABEL_COLOR, L.header.w - px(80));
    if (inside(L.close_cross, mouse_x_, mouse_y_)) {
      fill(L.close_cross, PANEL_BORDER_COLOR);
    }
    const int inset = px(9);
    const SDL_Rect c = L.close_cross;
    SDL_SetRenderDrawColor(renderer_, LABEL_COLOR.r, LABEL_COLOR.g, LABEL_COLOR.b, 255);
    for (int k = 0; k < std::max(2, px(1.5)); ++k) {
      SDL_RenderDrawLine(renderer_, c.x + inset + k, c.y + inset, c.x + c.w - inset - 1 + k, c.y + c.h - inset - 1);
      SDL_RenderDrawLine(renderer_, c.x + c.w - inset - 1 + k, c.y + inset, c.x + inset + k, c.y + c.h - inset - 1);
    }
  }

  // tab column
  const std::vector<ControlSection>& sections = get_control_sections();
  fill(L.tab_column, TAB_COLUMN_COLOR);
  fill({L.tab_column.x + L.tab_column.w - 1, L.tab_column.y, 1, L.tab_column.h}, SEPARATOR_COLOR);
  for (int i = 0; i < tab_count(); ++i) {
    const SDL_Rect& r = L.tabs[i];
    const bool selected = tab_ == i;
    if (selected) {
      fill(r, TAB_SELECTED_COLOR);
      fill({r.x, r.y, px(3), r.h}, CURRENT_BORDER_COLOR);
    } else if (inside(r, mouse_x_, mouse_y_)) {
      fill(r, TAB_HOVER_COLOR);
    }
    const int h = TTF_FontHeight(font(Role::Label));
    draw_text(Role::Label, sections[static_cast<size_t>(i)].title, r.x + px(14), r.y + (r.h - h) / 2, selected ? AMBER_TEXT_COLOR : TAB_TEXT_COLOR, r.w - px(18));
  }

  // content, clipped and scrolled
  {
    const SDL_Rect clip = L.content;
    SDL_RenderSetClipRect(renderer_, &clip);
    const int top = L.content.y - scroll_;
    draw_text(Role::Title, sections[static_cast<size_t>(tab_)].title, L.keys_x, top + L.title_y, LABEL_COLOR, L.content.w - 2 * px(SIDE_PAD));
    for (size_t i = 0; i < L.note_lines.size(); ++i) {
      draw_text(Role::Hint, L.note_lines[i], L.keys_x, top + L.note_y + static_cast<int>(i) * (TTF_FontHeight(font(Role::Hint)) + px(2)), HINT_COLOR);
    }
    for (size_t index = 0; index < L.rows.size(); ++index) {
      const Row& row = L.rows[index];
      const int row_top = top + row.y;
      if (row_top + row.h < L.content.y || row_top > L.content.y + L.content.h) {
        continue;
      }
      fill({L.keys_x, row_top, L.content.x + L.content.w - px(SIDE_PAD) - L.keys_x, 1}, SEPARATOR_COLOR);
      const int pad = px(ROW_PAD);
      for (const Keycap& cap : row.keys) {
        const SDL_Rect r{L.keys_x + cap.rect.x, row_top + pad + cap.rect.y, cap.rect.w, cap.rect.h};
        if (cap.is_separator) {
          draw_text_centered(Role::Hint, cap.text, r, HINT_COLOR);
        } else {
          draw_keycap(r, cap.text);
        }
      }
      for (size_t line = 0; line < row.lines.size(); ++line) {
        draw_text(Role::Body, row.lines[line], L.desc_x, row_top + pad + row.text_y + static_cast<int>(line) * L.line_step, CHOICE_TEXT_COLOR, L.desc_w);
      }
    }
    if (!L.rows.empty()) {
      const Row& last = L.rows.back();
      fill({L.keys_x, top + last.y + last.h, L.content.x + L.content.w - px(SIDE_PAD) - L.keys_x, 1}, SEPARATOR_COLOR);
    }
    if (L.content_height > L.content.h) {
      const int track_w = px(4);
      const SDL_Rect track{L.content.x + L.content.w - px(10), L.content.y + px(6), track_w, L.content.h - px(12)};
      fill(track, SEPARATOR_COLOR);
      const double visible = static_cast<double>(L.content.h) / static_cast<double>(L.content_height);
      const int thumb_h = std::max(px(24), static_cast<int>(std::lround(track.h * visible)));
      const int range = std::max(1, L.content_height - L.content.h);
      const int thumb_y = track.y + static_cast<int>(std::lround(static_cast<double>(track.h - thumb_h) * static_cast<double>(scroll_) / static_cast<double>(range)));
      fill({track.x, thumb_y, track_w, thumb_h}, PANEL_BORDER_COLOR);
    }
    SDL_RenderSetClipRect(renderer_, nullptr);
  }

  // footer
  fill(L.footer, FOOTER_COLOR);
  fill({L.footer.x, L.footer.y, L.footer.w, 1}, PANEL_BORDER_COLOR);
  {
    const int h = TTF_FontHeight(font(Role::Hint));
    draw_text(Role::Hint, "Up / Down or Tab: switch group        Wheel: scroll        H or Esc: close", L.footer.x + px(20), L.footer.y + (L.footer.h - h) / 2, HINT_COLOR, L.close_button.x - L.footer.x - px(40));
    const SDL_Rect& r = L.close_button;
    fill(r, inside(r, mouse_x_, mouse_y_) ? CHOICE_HOVER_COLOR : CHOICE_BG_COLOR);
    outline(r, CHOICE_BORDER_COLOR);
    draw_text_centered(Role::Body, "Close (Esc)", r, CHOICE_TEXT_COLOR);
  }

  outline(L.panel, PANEL_BORDER_COLOR);

  if (had_clip == SDL_TRUE) {
    SDL_RenderSetClipRect(renderer_, &previous_clip);
  }
  SDL_SetRenderDrawBlendMode(renderer_, previous_blend);
}

// ---- Events ----

bool HelpPanel::handle_click(int x, int y) {
  compute_layout();
  const Layout& L = layout_;
  if (!inside(L.panel, x, y) || inside(L.close_cross, x, y) || inside(L.close_button, x, y)) {
    close();
    return true;
  }
  for (int i = 0; i < tab_count(); ++i) {
    if (inside(L.tabs[i], x, y)) {
      select_tab(i);
      return true;
    }
  }
  return true;  // a click elsewhere in the panel is swallowed: the panel is modal
}

bool HelpPanel::handle_key(const SDL_Keysym& keysym) {
  const bool shift = (keysym.mod & KMOD_SHIFT) != 0;
  const SDL_Keycode key = keysym.sym;
  compute_layout();
  const int count = tab_count();
  if (key == SDLK_ESCAPE || key == SDLK_h) {
    close();
  } else if (key == SDLK_UP || key == SDLK_LEFT || (key == SDLK_TAB && shift)) {
    select_tab((tab_ + count - 1) % count);
  } else if (key == SDLK_DOWN || key == SDLK_RIGHT || key == SDLK_TAB) {
    select_tab((tab_ + 1) % count);
  } else if ((key >= SDLK_1 && key <= SDLK_9) || (key >= SDLK_KP_1 && key <= SDLK_KP_9)) {
    select_tab(key >= SDLK_KP_1 && key <= SDLK_KP_9 ? key - SDLK_KP_1 : key - SDLK_1);
  } else if (key == SDLK_0 || key == SDLK_KP_0) {
    select_tab(9);
  } else if (key == SDLK_PAGEUP) {
    scroll_by(-layout_.content.h * 9 / 10);
  } else if (key == SDLK_PAGEDOWN) {
    scroll_by(layout_.content.h * 9 / 10);
  } else if (key == SDLK_HOME) {
    scroll_by(-layout_.content_height);
  } else if (key == SDLK_END) {
    scroll_by(layout_.content_height);
  }
  return true;
}

bool HelpPanel::handle_event(const SDL_Event& event) {
  if (!open_) {
    if (swallow_release_) {
      // The release of the left click that closed the panel. A new press first forgets it, so a lost release can never eat a later one.
      if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
        swallow_release_ = false;
        return true;
      }
      if (event.type == SDL_MOUSEBUTTONDOWN) {
        swallow_release_ = false;
      }
    }
    return false;
  }
  switch (event.type) {
    case SDL_MOUSEMOTION:
      mouse_x_ = event.motion.x;
      mouse_y_ = event.motion.y;
      return true;
    case SDL_MOUSEBUTTONDOWN:
      mouse_x_ = event.button.x;
      mouse_y_ = event.button.y;
      if (event.button.button == SDL_BUTTON_LEFT) {
        swallow_release_ = true;
      }
      compute_layout();
      if (event.button.button != SDL_BUTTON_LEFT && !inside(layout_.panel, mouse_x_, mouse_y_)) {
        close();
        return true;
      }
      return event.button.button != SDL_BUTTON_LEFT || handle_click(event.button.x, event.button.y);
    case SDL_MOUSEBUTTONUP:
      if (event.button.button == SDL_BUTTON_LEFT) {
        swallow_release_ = false;
      }
      return true;
    case SDL_MOUSEWHEEL: {
      compute_layout();
      if (layout_.content_height > layout_.content.h && event.wheel.y != 0) {
        const int direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
        scroll_by(-direction * event.wheel.y * px(46));
      }
      return true;
    }
    case SDL_KEYDOWN:
      return handle_key(event.key.keysym);
    default:
      return false;
  }
}
