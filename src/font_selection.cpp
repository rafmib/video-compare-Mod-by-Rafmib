#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// Windows headers come before SDL's (which pull in windows.h with other settings and then hide SHGetKnownFolderPath).
// commdlg.h (GetOpenFileNameW) and shlobj.h come after windows.h; knownfolders.h supplies FOLDERID_Fonts (its GUID lives in libuuid).
#include <commdlg.h>
#include <knownfolders.h>
#include <shlobj.h>
#endif
#include "font_selection.h"
#include <cstdint>
#include <stdexcept>
#include "inter_regular_ttf.h"
#include "inter_semibold_ttf.h"
#include "source_code_pro_regular_ttf.h"
#include "string_utils.h"
extern "C" {
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
}

#if !SDL_TTF_VERSION_ATLEAST(2, 0, 18)
#error "SDL2_ttf >= 2.0.18 required for TTF_GlyphIsProvided32"
#endif

namespace {

bool codepoint_requires_glyph(uint32_t cp) {
  return cp > 0x001F && cp != 0x007F;
}

bool decode_next_utf8_codepoint(const char*& ptr, const char* end, uint32_t& cp_out) {
  if (ptr >= end) {
    return false;
  }

  const unsigned char b0 = static_cast<unsigned char>(*ptr);

  if (b0 <= 0x7F) {
    cp_out = b0;
    ++ptr;
    return true;
  }

  if (b0 >= 0xC2 && b0 <= 0xDF) {
    if (end - ptr < 2) {
      return false;
    }
    const unsigned char b1 = static_cast<unsigned char>(ptr[1]);
    if ((b1 & 0xC0) != 0x80) {
      return false;
    }
    cp_out = ((static_cast<uint32_t>(b0) & 0x1F) << 6) | (static_cast<uint32_t>(b1) & 0x3F);
    if (cp_out < 0x80) {
      return false;
    }
    ptr += 2;
    return true;
  }

  if (b0 >= 0xE0 && b0 <= 0xEF) {
    if (end - ptr < 3) {
      return false;
    }
    const unsigned char b1 = static_cast<unsigned char>(ptr[1]);
    const unsigned char b2 = static_cast<unsigned char>(ptr[2]);
    if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
      return false;
    }
    cp_out = ((static_cast<uint32_t>(b0) & 0x0F) << 12) | ((static_cast<uint32_t>(b1) & 0x3F) << 6) | (static_cast<uint32_t>(b2) & 0x3F);
    if (b0 == 0xE0 && b1 < 0xA0) {
      return false;
    }
    if (b0 == 0xED && b1 >= 0xA0) {
      return false;
    }
    if (cp_out < 0x800) {
      return false;
    }
    ptr += 3;
    return true;
  }

  if (b0 >= 0xF0 && b0 <= 0xF4) {
    if (end - ptr < 4) {
      return false;
    }
    const unsigned char b1 = static_cast<unsigned char>(ptr[1]);
    const unsigned char b2 = static_cast<unsigned char>(ptr[2]);
    const unsigned char b3 = static_cast<unsigned char>(ptr[3]);
    if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
      return false;
    }
    cp_out = ((static_cast<uint32_t>(b0) & 0x07) << 18) | ((static_cast<uint32_t>(b1) & 0x3F) << 12) | ((static_cast<uint32_t>(b2) & 0x3F) << 6) | (static_cast<uint32_t>(b3) & 0x3F);
    if (b0 == 0xF0 && b1 < 0x90) {
      return false;
    }
    if (b0 == 0xF4 && b1 > 0x8F) {
      return false;
    }
    if (cp_out < 0x10000 || cp_out > 0x10FFFF) {
      return false;
    }
    ptr += 4;
    return true;
  }

  return false;
}

}  // namespace

namespace {

template <typename T>
T check_sdl(T value, const char* context) {
  if (!value) {
    throw std::runtime_error{std::string("SDL ") + context + " - " + SDL_GetError()};
  }
  return value;
}

[[nodiscard]] TTF_Font* open_embedded_font_data(const char* data, size_t length, const char* family_name, int point_size, const char* text_role) {
  SDL_RWops* rw = check_sdl(SDL_RWFromConstMem(data, static_cast<int>(length)), "get pointer to font");

  TTF_Font* font = TTF_OpenFontRW(rw, 1, point_size);
  if (font == nullptr) {
    const char* ttf_error = TTF_GetError();
    const std::string raw_error = (ttf_error != nullptr && *ttf_error != '\0') ? ttf_error : "unknown error";
    throw std::runtime_error{string_sprintf("TTF open %s %s (%d pt) - %s", family_name, text_role, point_size, raw_error.c_str())};
  }
  return font;
}

[[nodiscard]] TTF_Font* open_embedded_font(int point_size, const char* text_role) {
  return open_embedded_font_data(SOURCE_CODE_PRO_REGULAR_TTF, SOURCE_CODE_PRO_REGULAR_TTF_LEN, "Source Code Pro", point_size, text_role);
}

bool file_is_readable(const std::string& path) {
  SDL_RWops* rw = SDL_RWFromFile(path.c_str(), "rb");
  if (rw == nullptr) {
    return false;
  }
  SDL_RWclose(rw);
  return true;
}

#ifdef _WIN32
std::string narrow_utf8(const std::wstring& text) {
  if (text.empty()) {
    return std::string();
  }
  const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &result[0], count, nullptr, nullptr);
  return result;
}
#endif

std::string effective_fonts_dir(const std::string& fonts_dir) {
  return fonts_dir.empty() ? windows_fonts_directory() : fonts_dir;
}

}  // namespace

std::string windows_fonts_directory() {
#ifdef _WIN32
  static const std::string folder = []() -> std::string {
    std::string result;
    PWSTR known_folder = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Fonts, KF_FLAG_DEFAULT, nullptr, &known_folder)) && known_folder != nullptr) {
      result = narrow_utf8(known_folder);
    }
    if (known_folder != nullptr) {
      CoTaskMemFree(known_folder);
    }
    if (result.empty()) {
      wchar_t windows_dir[MAX_PATH] = {0};
      if (GetWindowsDirectoryW(windows_dir, MAX_PATH) > 0) {
        result = narrow_utf8(std::wstring(windows_dir) + L"\\Fonts");
      }
    }
    return result;
  }();
  return folder;
#else
  return std::string();
#endif
}

bool find_segoe_ui_files(const std::string& fonts_dir, SegoeUiFiles* files_out) {
  if (fonts_dir.empty()) {
    return false;
  }
  const char last = fonts_dir.back();
  const std::string prefix = (last == '/' || last == '\\') ? fonts_dir : fonts_dir + "/";
  SegoeUiFiles files;
  files.regular = prefix + "segoeui.ttf";
  if (!file_is_readable(files.regular)) {
    return false;
  }
  files.semibold = prefix + "seguisb.ttf";
  if (!file_is_readable(files.semibold)) {
    files.semibold = files.regular;
  }
  if (files_out != nullptr) {
    *files_out = files;
  }
  return true;
}

bool segoe_ui_available(const std::string& fonts_dir) {
  if (fonts_dir.empty()) {
    // The system folder does not change while the program runs; the settings dialog asks every frame.
    static const bool available = find_segoe_ui_files(windows_fonts_directory(), nullptr);
    return available;
  }
  return find_segoe_ui_files(fonts_dir, nullptr);
}

FontMode resolve_font_mode(const FontSelection& selection, const std::string& fonts_dir) {
  switch (selection.mode) {
    case FontMode::Auto:
    case FontMode::SegoeUI:
      return segoe_ui_available(fonts_dir) ? FontMode::SegoeUI : FontMode::SourceCodePro;
    case FontMode::SourceCodePro:
    case FontMode::Inter:
    case FontMode::CustomFile:
      break;
  }
  return selection.mode;
}

FontSelection parse_font_selection(const std::string& value) {
  if (value.empty()) {
    throw std::logic_error{"--font requires a non-empty value"};
  }
  if (value == "auto") {
    return FontSelection{FontMode::Auto, {}};
  }
  if (value == "segoe") {
    return FontSelection{FontMode::SegoeUI, {}};
  }
  if (value == "inter") {
    return FontSelection{FontMode::Inter, {}};
  }
  if (value == "scp") {
    return FontSelection{FontMode::SourceCodePro, {}};
  }
  if (value == "sarasa") {
    throw std::logic_error{"The Sarasa Mono SC font is no longer bundled; pass the path of a font file to --font instead (e.g. --font C:/Windows/Fonts/msyh.ttc)"};
  }
  return FontSelection{FontMode::CustomFile, value};
}

std::string interface_font_choice_name(const FontSelection& selection, const std::string& fonts_dir) {
  switch (resolve_font_mode(selection, fonts_dir)) {
    case FontMode::SegoeUI:
      return "segoe";
    case FontMode::Inter:
      return "inter";
    case FontMode::CustomFile:
      return "custom";
    case FontMode::Auto:
    case FontMode::SourceCodePro:
    default:
      return "scp";
  }
}

std::string ui_font_display_name(const FontSelection& selection, const std::string& fonts_dir) {
  switch (resolve_font_mode(selection, fonts_dir)) {
    case FontMode::SegoeUI:
      return "Segoe UI";
    case FontMode::Inter:
      return "Inter";
    case FontMode::CustomFile:
      return selection.custom_file_path;
    case FontMode::Auto:
    case FontMode::SourceCodePro:
    default:
      return "Source Code Pro";
  }
}

TTF_Font* open_ui_font_at_size(const FontSelection& selection, int point_size, const char* text_role) {
  if (selection.mode == FontMode::CustomFile) {
    if (selection.custom_file_path.empty()) {
      throw std::logic_error{"CustomFile font mode requires a non-empty path"};
    }
    return open_custom_font_file(selection.custom_file_path, point_size, text_role);
  }
  return open_embedded_font(point_size, text_role);
}

TTF_Font* open_interface_font_at_size(const FontSelection& selection, int point_size, FontWeight weight, const char* text_role, const std::string& fonts_dir) {
  const bool semibold = weight == FontWeight::SemiBold;
  switch (resolve_font_mode(selection, fonts_dir)) {
    case FontMode::SegoeUI: {
      SegoeUiFiles files;
      if (find_segoe_ui_files(effective_fonts_dir(fonts_dir), &files)) {
        return open_custom_font_file(semibold ? files.semibold : files.regular, point_size, text_role);
      }
      break;
    }
    case FontMode::Inter:
      if (semibold) {
        return open_embedded_font_data(INTER_SEMIBOLD_TTF, INTER_SEMIBOLD_TTF_LEN, "Inter SemiBold", point_size, text_role);
      }
      return open_embedded_font_data(INTER_REGULAR_TTF, INTER_REGULAR_TTF_LEN, "Inter", point_size, text_role);
    case FontMode::CustomFile:
      return open_ui_font_at_size(selection, point_size, text_role);
    case FontMode::Auto:
    case FontMode::SourceCodePro:
    default:
      break;
  }
  return open_embedded_font(point_size, text_role);
}

std::string pick_font_file(SDL_Window* parent) {
#ifdef _WIN32
  HWND owner = nullptr;
  if (parent != nullptr) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(parent, &info) == SDL_TRUE && info.subsystem == SDL_SYSWM_WINDOWS) {
      owner = info.info.win.window;
    }
  }
  wchar_t buffer[4096] = {0};
  // Filter pairs end with a double NUL.
  static const wchar_t FILTER[] = L"Font files (*.ttf;*.otf;*.ttc)\0*.ttf;*.otf;*.ttc\0All files (*.*)\0*.*\0";
  OPENFILENAMEW dialog;
  ZeroMemory(&dialog, sizeof(dialog));
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = owner;
  dialog.lpstrFilter = FILTER;
  dialog.nFilterIndex = 1;
  dialog.lpstrFile = buffer;
  dialog.nMaxFile = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
  dialog.lpstrTitle = L"Choose the interface font";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (GetOpenFileNameW(&dialog) == 0) {
    return std::string();
  }
  return narrow_utf8(buffer);
#else
  (void)parent;
  return std::string();
#endif
}

namespace {

// Observed SDL_RWFromFile messages (not assumed for every build):
//   "Couldn't open <path>"
//   "Couldn't open <path>: <reason>"
// Trailing CR/LF immediately after the path is tolerated. A longer filename
// that only shares this prefix is left unchanged.
std::string strip_duplicate_path_from_ttf_error(const std::string& path, const std::string& ttf_error) {
  const std::string prefix = "Couldn't open " + path;
  if (ttf_error.compare(0, prefix.size(), prefix) != 0) {
    return ttf_error;
  }

  const size_t i = prefix.size();
  if (i == ttf_error.size()) {
    return {};
  }

  const char boundary = ttf_error[i];
  if (boundary != ':' && boundary != '\r' && boundary != '\n') {
    return ttf_error;
  }

  if (boundary == ':') {
    size_t j = i + 1;
    if (j < ttf_error.size() && ttf_error[j] == ' ') {
      ++j;
    }
    return ttf_error.substr(j);
  }

  size_t j = i;
  while (j < ttf_error.size() && (ttf_error[j] == '\r' || ttf_error[j] == '\n')) {
    ++j;
  }
  if (j == ttf_error.size()) {
    return {};
  }
  return ttf_error;
}

}  // namespace

std::string format_custom_font_open_error(const std::string& path, int point_size, const char* text_role, const char* ttf_error) {
  const std::string raw_error = (ttf_error != nullptr && *ttf_error != '\0') ? ttf_error : "unknown error";
  std::string reason = strip_duplicate_path_from_ttf_error(path, raw_error);
  if (reason.empty()) {
    reason = "unknown error";
  }
  return string_sprintf("failed to open custom UI font '%s' for %s (%d pt): %s", path.c_str(), text_role, point_size, reason.c_str());
}

TTF_Font* open_custom_font_file(const std::string& path, int point_size, const char* text_role) {
  TTF_Font* font = TTF_OpenFont(path.c_str(), point_size);
  if (font == nullptr) {
    const char* ttf_error = TTF_GetError();
    throw std::runtime_error{format_custom_font_open_error(path, point_size, text_role, ttf_error)};
  }
  return font;
}

bool font_supports_utf8_text(TTF_Font* font, const std::string& text, bool* malformed_utf8_out) {
  if (font == nullptr) {
    throw std::logic_error{"font_supports_utf8_text called with null TTF_Font"};
  }

  if (malformed_utf8_out != nullptr) {
    *malformed_utf8_out = false;
  }

  const char* ptr = text.data();
  const char* end = ptr + text.size();
  uint32_t cp = 0;
  bool all_glyphs_supported = true;

  while (ptr < end) {
    if (!decode_next_utf8_codepoint(ptr, end, cp)) {
      if (malformed_utf8_out != nullptr) {
        *malformed_utf8_out = true;
      }
      return false;
    }

    if (all_glyphs_supported && codepoint_requires_glyph(cp) && !TTF_GlyphIsProvided32(font, static_cast<Uint32>(cp))) {
      all_glyphs_supported = false;
    }
  }

  return all_glyphs_supported;
}

AutoFontLabelReport inspect_auto_font_labels(TTF_Font* scp_probe_font, const std::string& left_label, const std::string& right_label) {
  bool left_malformed = false;
  bool right_malformed = false;

  const bool left_supported = font_supports_utf8_text(scp_probe_font, left_label, &left_malformed);
  const bool right_supported = font_supports_utf8_text(scp_probe_font, right_label, &right_malformed);

  AutoFontLabelReport report;
  report.malformed_utf8 = left_malformed || right_malformed;
  report.missing_glyphs = (!left_supported && !left_malformed) || (!right_supported && !right_malformed);
  return report;
}
