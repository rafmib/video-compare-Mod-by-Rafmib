#pragma once
#include <SDL2/SDL_ttf.h>
#include <string>
#include "core_types.h"

// Interface font. The interface text (settings dialog, transport button labels,
// chips, tooltips, notifications) uses the interface font; text whose digits or columns must stay aligned (time, rates, the
// corner boxes, the V and H overlays) always uses the fixed-width font: Source Code Pro, or the custom file when one is chosen
// (a custom file is used for everything, so file names in any script can be drawn).
//
// Fonts of Windows live in the Windows fonts folder. `fonts_dir` below is that folder; an empty string means "ask the system"
// (empty on systems other than Windows), tests pass their own folder.

// The Windows fonts folder (C:\Windows\Fonts or wherever the system keeps it), "" when not on Windows.
[[nodiscard]] std::string windows_fonts_directory();

struct SegoeUiFiles {
  std::string regular;   // segoeui.ttf
  std::string semibold;  // seguisb.ttf; the regular file when the semibold one is missing
};
// False when segoeui.ttf is not in fonts_dir (or fonts_dir is empty and the system has no fonts folder).
[[nodiscard]] bool find_segoe_ui_files(const std::string& fonts_dir, SegoeUiFiles* files_out = nullptr);
[[nodiscard]] bool segoe_ui_available(const std::string& fonts_dir = std::string());

// The mode that will really be used: Auto becomes SegoeUI when its files exist and SourceCodePro otherwise, SegoeUI without
// its files becomes SourceCodePro. SourceCodePro, Inter and CustomFile are returned as they are.
[[nodiscard]] FontMode resolve_font_mode(const FontSelection& selection, const std::string& fonts_dir = std::string());

// Parses a --font value or a `font` key of the settings file: auto, segoe, inter, scp, or a path of a font file.
// Throws std::logic_error for an empty value and for the retired "sarasa".
[[nodiscard]] FontSelection parse_font_selection(const std::string& value);
// The value of the settings dialog's choice for a selection: "segoe", "inter", "scp" or "custom".
[[nodiscard]] std::string interface_font_choice_name(const FontSelection& selection, const std::string& fonts_dir = std::string());

// Name of the interface font a selection uses: the font file path for CustomFile, otherwise "Segoe UI", "Inter" or "Source Code Pro".
[[nodiscard]] std::string ui_font_display_name(const FontSelection& selection, const std::string& fonts_dir = std::string());

[[nodiscard]] TTF_Font* open_custom_font_file(const std::string& path, int point_size, const char* text_role);
// text_role must be a controlled literal such as "small text" or "large text".

[[nodiscard]] std::string format_custom_font_open_error(const std::string& path, int point_size, const char* text_role, const char* ttf_error);

// The fixed-width font: the custom file for CustomFile, Source Code Pro for every other mode.
[[nodiscard]] TTF_Font* open_ui_font_at_size(const FontSelection& selection, int point_size, const char* text_role);

enum class FontWeight { Regular, SemiBold };
// The interface font: Segoe UI (regular or semibold file), Inter (regular or SemiBold), Source Code Pro, or the custom file.
// Source Code Pro and custom files have a single face, so SemiBold gives their regular face (no synthetic bold).
[[nodiscard]] TTF_Font* open_interface_font_at_size(const FontSelection& selection, int point_size, FontWeight weight, const char* text_role, const std::string& fonts_dir = std::string());

// Native file picker for a font file (.ttf, .otf, .ttc); returns the UTF-8 path, or "" when cancelled or not on Windows.
// parent may be null.
[[nodiscard]] std::string pick_font_file(SDL_Window* parent);

// Returns false if UTF-8 malformed or any required glyph missing.
[[nodiscard]] bool font_supports_utf8_text(TTF_Font* font, const std::string& text, bool* malformed_utf8_out = nullptr);

struct AutoFontLabelReport {
  bool malformed_utf8{false};  // a label is not well-formed UTF-8
  bool missing_glyphs{false};  // a label is well-formed but the font lacks a glyph it needs
};

// The fixed-width text always draws with Source Code Pro; this only reports labels it cannot draw completely
// (missing glyphs are rendered as fallback boxes). scp_probe_font must be Source Code Pro.
[[nodiscard]] AutoFontLabelReport inspect_auto_font_labels(TTF_Font* scp_probe_font, const std::string& left_label, const std::string& right_label);
