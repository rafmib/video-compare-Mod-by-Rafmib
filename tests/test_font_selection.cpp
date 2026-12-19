#define SDL_MAIN_HANDLED
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include "font_selection.h"
#include "source_code_pro_regular_ttf.h"
extern "C" {
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
}

#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static int failures = 0;

static void expect(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL %s\n", message);
    failures++;
    return;
  }
  std::printf("PASS %s\n", message);
}

struct SdlTtfFixture {
  SdlTtfFixture() {
    if (SDL_Init(0) != 0) {
      throw std::runtime_error{std::string("SDL_Init failed: ") + SDL_GetError()};
    }
    if (TTF_Init() != 0) {
      SDL_Quit();
      throw std::runtime_error{std::string("TTF_Init failed: ") + TTF_GetError()};
    }
  }

  ~SdlTtfFixture() {
    TTF_Quit();
    SDL_Quit();
  }
};

class TempFontFile {
 public:
  TempFontFile() {
    const char* tmpdir = std::getenv("TMPDIR");
    if (tmpdir == nullptr || tmpdir[0] == '\0') {
#ifdef _WIN32
      char win_tmp[MAX_PATH];
      if (GetTempPathA(sizeof(win_tmp), win_tmp) == 0) {
        throw std::runtime_error{"GetTempPathA failed"};
      }
      tmpdir = win_tmp;
#else
      tmpdir = "/tmp";
#endif
    }

    path_ = tmpdir;
    if (path_.back() != '/' && path_.back() != '\\') {
      path_ += '/';
    }
    path_ += "vc_font_XXXXXX";

    std::vector<char> buf(path_.begin(), path_.end());
    buf.push_back('\0');

#ifdef _WIN32
    if (_mktemp(buf.data()) == nullptr) {
      throw std::runtime_error{"_mktemp failed"};
    }
    path_ = buf.data();
    fd_ = open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_BINARY, 0600);
#else
    fd_ = mkstemp(buf.data());
    if (fd_ == -1) {
      throw std::runtime_error{"mkstemp failed"};
    }
    path_ = buf.data();
#endif

    if (fd_ == -1) {
      throw std::runtime_error{"failed to open temp font file"};
    }

    const ssize_t written =
#ifdef _WIN32
        _write(fd_, SOURCE_CODE_PRO_REGULAR_TTF, SOURCE_CODE_PRO_REGULAR_TTF_LEN);
#else
        write(fd_, SOURCE_CODE_PRO_REGULAR_TTF, SOURCE_CODE_PRO_REGULAR_TTF_LEN);
#endif
    if (written != static_cast<ssize_t>(SOURCE_CODE_PRO_REGULAR_TTF_LEN)) {
      throw std::runtime_error{"incomplete temp font write"};
    }

#ifdef _WIN32
    _close(fd_);
#else
    close(fd_);
#endif
    fd_ = -1;
  }

  ~TempFontFile() {
    if (!path_.empty()) {
      std::remove(path_.c_str());
    }
  }

  const std::string& path() const { return path_; }

  TempFontFile(const TempFontFile&) = delete;
  TempFontFile& operator=(const TempFontFile&) = delete;

 private:
  std::string path_;
  int fd_{-1};
};

// A folder standing in for the Windows fonts folder; the font files in it are copies of Source Code Pro.
class FakeFontsFolder {
 public:
  explicit FakeFontsFolder(const std::string& unique_base) : path_{unique_base + "_dir"} {
#ifdef _WIN32
    _mkdir(path_.c_str());
#else
    mkdir(path_.c_str(), 0700);
#endif
  }

  void add(const char* file_name) {
    const std::string file = path_ + "/" + file_name;
    SDL_RWops* rw = SDL_RWFromFile(file.c_str(), "wb");
    if (rw == nullptr) {
      throw std::runtime_error{"cannot write a fake font file"};
    }
    SDL_RWwrite(rw, SOURCE_CODE_PRO_REGULAR_TTF, 1, SOURCE_CODE_PRO_REGULAR_TTF_LEN);
    SDL_RWclose(rw);
    files_.push_back(file);
  }

  ~FakeFontsFolder() {
    for (const std::string& file : files_) {
      std::remove(file.c_str());
    }
#ifdef _WIN32
    _rmdir(path_.c_str());
#else
    rmdir(path_.c_str());
#endif
  }

  const std::string& path() const { return path_; }

  FakeFontsFolder(const FakeFontsFolder&) = delete;
  FakeFontsFolder& operator=(const FakeFontsFolder&) = delete;

 private:
  std::string path_;
  std::vector<std::string> files_;
};

static bool utf8_is_well_formed(TTF_Font* probe, const std::string& text) {
  bool malformed = false;
  (void)font_supports_utf8_text(probe, text, &malformed);
  return !malformed;
}

static void test_utf8_well_formed(TTF_Font* probe) {
  expect(utf8_is_well_formed(probe, "hello"), "ASCII hello");
  expect(utf8_is_well_formed(probe, "Résumé"), "Latin supplement");
  expect(utf8_is_well_formed(probe, "日本語"), "BMP CJK");
  expect(utf8_is_well_formed(probe, "\xF0\x9F\x98\x80"), "U+1F600 supplementary plane");

  expect(!utf8_is_well_formed(probe, "\xFF"), "invalid leading byte");
  expect(!utf8_is_well_formed(probe, "\xC2"), "truncated two-byte sequence");
  expect(!utf8_is_well_formed(probe, "\xE0\xA0"), "truncated three-byte sequence");
  expect(!utf8_is_well_formed(probe, "\xF0\x9F\x98"), "truncated four-byte sequence");
  expect(!utf8_is_well_formed(probe, "\xC2\x28"), "invalid continuation byte");
  expect(!utf8_is_well_formed(probe, "\xC0\xAF"), "overlong encoding");
  expect(!utf8_is_well_formed(probe, "\xED\xA0\x80"), "UTF-16 surrogate encoding");
  expect(!utf8_is_well_formed(probe, "\xF4\x90\x80\x80"), "code point above U+10FFFF");
}

static TTF_Font* open_scp_probe() {
  return open_ui_font_at_size(FontSelection{FontMode::SourceCodePro, {}}, 16, "probe");
}

static void test_font_supports_utf8_text(TTF_Font* probe) {
  expect(font_supports_utf8_text(probe, "hello"), "ASCII supported by SCP");
  expect(font_supports_utf8_text(probe, "Résumé"), "two-byte UTF-8 supported by SCP");

  bool malformed = false;
  expect(!font_supports_utf8_text(probe, "bad\xffname.mp4", &malformed), "malformed UTF-8 unsupported");
  expect(malformed, "malformed UTF-8 sets malformed flag");

  malformed = true;
  expect(!font_supports_utf8_text(probe, "普通话视频.mp4", &malformed), "missing CJK glyph unsupported");
  expect(!malformed, "missing glyph does not set malformed flag");

  malformed = false;
  expect(!font_supports_utf8_text(probe, "\xE6\x99\xAE\xFF", &malformed), "unsupported glyph then 0xFF unsupported");
  expect(malformed, "0xFF after missing glyph sets malformed flag");

  bool threw = false;
  try {
    (void)font_supports_utf8_text(nullptr, "hello");
  } catch (const std::logic_error&) {
    threw = true;
  }
  expect(threw, "null font throws logic_error");
}

static void test_display_names() {
  const std::string none = "/nonexistent/vc_fonts_folder";
  expect(ui_font_display_name(FontSelection{FontMode::Auto, {}}, none) == "Source Code Pro", "auto without Segoe UI uses Source Code Pro");
  expect(ui_font_display_name(FontSelection{FontMode::SourceCodePro, {}}, none) == "Source Code Pro", "scp uses Source Code Pro");
  expect(ui_font_display_name(FontSelection{FontMode::Inter, {}}, none) == "Inter", "inter uses Inter");
  expect(ui_font_display_name(FontSelection{FontMode::SegoeUI, {}}, none) == "Source Code Pro", "segoe without its files shows Source Code Pro");
  expect(ui_font_display_name(FontSelection{FontMode::CustomFile, "C:/fonts/My Font.ttf"}, none) == "C:/fonts/My Font.ttf", "custom file shows its path");
}

static void test_parse_font_selection() {
  expect(parse_font_selection("auto").mode == FontMode::Auto, "--font auto is the platform default");
  expect(parse_font_selection("segoe").mode == FontMode::SegoeUI, "--font segoe");
  expect(parse_font_selection("inter").mode == FontMode::Inter, "--font inter");
  expect(parse_font_selection("scp").mode == FontMode::SourceCodePro, "--font scp");
  expect(parse_font_selection("segoe").custom_file_path.empty() && parse_font_selection("inter").custom_file_path.empty(), "keywords carry no path");
  const FontSelection custom = parse_font_selection("C:/Windows/Fonts/msyh.ttc");
  expect(custom.mode == FontMode::CustomFile && custom.custom_file_path == "C:/Windows/Fonts/msyh.ttc", "--font <path> is a custom file");
  expect(parse_font_selection("Inter").mode == FontMode::CustomFile, "keywords are lower case: Inter is a path");

  bool empty_threw = false;
  try {
    (void)parse_font_selection("");
  } catch (const std::logic_error&) {
    empty_threw = true;
  }
  expect(empty_threw, "--font with an empty value throws");

  bool sarasa_threw = false;
  try {
    (void)parse_font_selection("sarasa");
  } catch (const std::logic_error& e) {
    sarasa_threw = std::string(e.what()).find("no longer bundled") != std::string::npos;
  }
  expect(sarasa_threw, "--font sarasa explains that it is gone");
}

static void test_platform_default_and_segoe_fallback(const std::string& unique_base) {
  const std::string none = "/nonexistent/vc_fonts_folder";
  expect(!segoe_ui_available(none), "Segoe UI is not available in a missing folder");
  expect(!find_segoe_ui_files(none), "no Segoe UI files in a missing folder");
  expect(!find_segoe_ui_files(""), "no Segoe UI files without a folder");
  expect(resolve_font_mode(FontSelection{FontMode::Auto, {}}, none) == FontMode::SourceCodePro, "auto falls back to Source Code Pro when Segoe UI is missing");
  expect(resolve_font_mode(FontSelection{FontMode::SegoeUI, {}}, none) == FontMode::SourceCodePro, "segoe falls back to Source Code Pro when Segoe UI is missing");
  expect(resolve_font_mode(FontSelection{FontMode::Inter, {}}, none) == FontMode::Inter, "inter is never replaced");
  expect(resolve_font_mode(FontSelection{FontMode::SourceCodePro, {}}, none) == FontMode::SourceCodePro, "scp is never replaced");
  expect(resolve_font_mode(FontSelection{FontMode::CustomFile, "x.ttf"}, none) == FontMode::CustomFile, "a custom file is never replaced");
  expect(interface_font_choice_name(FontSelection{FontMode::Auto, {}}, none) == "scp", "dialog choice of auto without Segoe UI is scp");
  expect(interface_font_choice_name(FontSelection{FontMode::CustomFile, "x.ttf"}, none) == "custom", "dialog choice of a custom file is custom");

  // The fallback opens a real font, never throws, and gives Source Code Pro.
  TTF_Font* fallback = open_interface_font_at_size(FontSelection{FontMode::SegoeUI, {}}, 16, FontWeight::SemiBold, "interface text", none);
  expect(fallback != nullptr && std::string(TTF_FontFaceFamilyName(fallback)) == "Source Code Pro", "segoe without its files opens Source Code Pro");
  TTF_CloseFont(fallback);

  {
    FakeFontsFolder only_regular(unique_base + "_a");
    only_regular.add("segoeui.ttf");
    SegoeUiFiles files;
    expect(find_segoe_ui_files(only_regular.path(), &files), "segoeui.ttf alone is enough");
    expect(files.semibold == files.regular, "a missing seguisb.ttf gives the regular file for semibold");
    expect(resolve_font_mode(FontSelection{FontMode::Auto, {}}, only_regular.path()) == FontMode::SegoeUI, "auto picks Segoe UI when its file exists");
    expect(ui_font_display_name(FontSelection{FontMode::Auto, {}}, only_regular.path()) == "Segoe UI", "auto shows Segoe UI when its file exists");
    expect(interface_font_choice_name(FontSelection{FontMode::Auto, {}}, only_regular.path()) == "segoe", "dialog choice of auto with Segoe UI is segoe");
    TTF_Font* regular = open_interface_font_at_size(FontSelection{FontMode::Auto, {}}, 16, FontWeight::Regular, "interface text", only_regular.path());
    TTF_Font* semibold = open_interface_font_at_size(FontSelection{FontMode::SegoeUI, {}}, 16, FontWeight::SemiBold, "interface text", only_regular.path());
    expect(regular != nullptr && semibold != nullptr, "regular and semibold Segoe UI open from a folder holding only segoeui.ttf");
    TTF_CloseFont(regular);
    TTF_CloseFont(semibold);
  }
  {
    FakeFontsFolder both(unique_base + "_b");
    both.add("segoeui.ttf");
    both.add("seguisb.ttf");
    SegoeUiFiles files;
    expect(find_segoe_ui_files(both.path() + "/", &files), "a trailing slash on the folder is accepted");
    expect(files.regular.size() > 12 && files.regular.substr(files.regular.size() - 11) == "segoeui.ttf", "regular file is segoeui.ttf");
    expect(files.semibold.size() > 12 && files.semibold.substr(files.semibold.size() - 11) == "seguisb.ttf", "semibold file is seguisb.ttf");
    TTF_Font* semibold = open_interface_font_at_size(FontSelection{FontMode::SegoeUI, {}}, 16, FontWeight::SemiBold, "interface text", both.path());
    expect(semibold != nullptr, "semibold Segoe UI opens from seguisb.ttf");
    TTF_CloseFont(semibold);
  }

  // The real system, when it has Segoe UI (Windows): the files are named after the family and the semibold face.
  if (segoe_ui_available()) {
    TTF_Font* regular = open_interface_font_at_size(FontSelection{FontMode::Auto, {}}, 16, FontWeight::Regular, "interface text");
    TTF_Font* semibold = open_interface_font_at_size(FontSelection{FontMode::Auto, {}}, 16, FontWeight::SemiBold, "interface text");
    expect(regular != nullptr && std::string(TTF_FontFaceFamilyName(regular)) == "Segoe UI", "the system Segoe UI opens as the platform default");
    expect(semibold != nullptr && std::string(TTF_FontFaceStyleName(semibold)).find("Semibold") != std::string::npos, "the system Segoe UI Semibold opens for the semibold weight");
    TTF_CloseFont(regular);
    TTF_CloseFont(semibold);
    expect(resolve_font_mode(FontSelection{FontMode::Auto, {}}) == FontMode::SegoeUI, "auto is Segoe UI on this machine");
  } else {
    expect(resolve_font_mode(FontSelection{FontMode::Auto, {}}) == FontMode::SourceCodePro, "auto is Source Code Pro on a machine without Segoe UI");
  }
}

static void test_open_interface_font(const std::string& custom_path) {
  TTF_Font* inter = open_interface_font_at_size(FontSelection{FontMode::Inter, {}}, 16, FontWeight::Regular, "interface text");
  TTF_Font* inter_semibold = open_interface_font_at_size(FontSelection{FontMode::Inter, {}}, 16, FontWeight::SemiBold, "interface text");
  expect(inter != nullptr && std::string(TTF_FontFaceFamilyName(inter)) == "Inter", "Inter regular opens");
  expect(inter != nullptr && std::string(TTF_FontFaceStyleName(inter)) == "Regular", "Inter regular is the regular face");
  expect(inter_semibold != nullptr && std::string(TTF_FontFaceStyleName(inter_semibold)).find("Semi") != std::string::npos, "Inter semibold is the SemiBold face");
  expect(inter != nullptr && TTF_GlyphIsProvided32(inter, 0x2026) != 0, "Inter has the ellipsis glyph");
  expect(inter != nullptr && TTF_FontHeight(inter) > 0, "Inter has a height");
  TTF_CloseFont(inter);
  TTF_CloseFont(inter_semibold);

  TTF_Font* scp_semibold = open_interface_font_at_size(FontSelection{FontMode::SourceCodePro, {}}, 16, FontWeight::SemiBold, "interface text");
  expect(scp_semibold != nullptr && std::string(TTF_FontFaceFamilyName(scp_semibold)) == "Source Code Pro" && TTF_GetFontStyle(scp_semibold) == TTF_STYLE_NORMAL, "scp semibold is the regular face without synthetic bold");
  TTF_CloseFont(scp_semibold);

  TTF_Font* custom = open_interface_font_at_size(FontSelection{FontMode::CustomFile, custom_path}, 16, FontWeight::SemiBold, "interface text");
  expect(custom != nullptr && TTF_GetFontStyle(custom) == TTF_STYLE_NORMAL, "a custom file is the interface font too, without synthetic bold");
  TTF_CloseFont(custom);

  // The fixed-width font does not follow the interface font.
  for (const FontMode mode : {FontMode::Auto, FontMode::SegoeUI, FontMode::Inter, FontMode::SourceCodePro}) {
    TTF_Font* fixed = open_ui_font_at_size(FontSelection{mode, {}}, 16, "small text");
    expect(fixed != nullptr && std::string(TTF_FontFaceFamilyName(fixed)) == "Source Code Pro", "the fixed-width font stays Source Code Pro whatever the interface font");
    TTF_CloseFont(fixed);
  }
  TTF_Font* fixed_custom = open_ui_font_at_size(FontSelection{FontMode::CustomFile, custom_path}, 16, "small text");
  expect(fixed_custom != nullptr, "the fixed-width font is the custom file for a custom selection");
  TTF_CloseFont(fixed_custom);

  bool threw = false;
  try {
    (void)open_interface_font_at_size(FontSelection{FontMode::CustomFile, {}}, 16, FontWeight::Regular, "interface text");
  } catch (const std::logic_error&) {
    threw = true;
  }
  expect(threw, "open_interface_font_at_size rejects an empty custom path");
}

static void test_format_custom_font_open_error() {
  const std::string path = "/tmp/My Font.ttf";
  expect(format_custom_font_open_error(path, 16, "small text", "Couldn't open /tmp/My Font.ttf: No such file or directory") == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): No such file or directory",
         "strip duplicated path from common SDL_ttf error");

  expect(format_custom_font_open_error(path, 16, "small text", "Couldn't open /tmp/My Font.ttf") == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): unknown error",
         "strip path-only SDL_ttf error without errno suffix");

  expect(format_custom_font_open_error(path, 16, "small text", "Couldn't open /tmp/My Font.ttf\r") == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): unknown error",
         "strip path-only SDL_ttf error with trailing CR");

  expect(format_custom_font_open_error(path, 24, "large text", "Library not initialized") == "failed to open custom UI font '/tmp/My Font.ttf' for large text (24 pt): Library not initialized", "preserve unrelated SDL_ttf error");

  expect(format_custom_font_open_error(path, 16, "small text", nullptr) == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): unknown error", "null ttf error");

  expect(format_custom_font_open_error(path, 16, "small text", "") == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): unknown error", "empty ttf error");

  const std::string spaced_path = "/path/with spaces/font";
  expect(format_custom_font_open_error(spaced_path, 16, "small text", "Couldn't open /path/with spaces/font: permission denied") == "failed to open custom UI font '/path/with spaces/font' for small text (16 pt): permission denied",
         "strip duplicated path when path contains spaces");

  expect(format_custom_font_open_error(spaced_path, 16, "small text", "Couldn't open /path/with spaces/font") == "failed to open custom UI font '/path/with spaces/font' for small text (16 pt): unknown error",
         "strip path-only SDL_ttf error when path contains spaces");

  expect(format_custom_font_open_error(path, 16, "small text", "Couldn't open /tmp/My Font.ttf.bak: ignored") == "failed to open custom UI font '/tmp/My Font.ttf' for small text (16 pt): Couldn't open /tmp/My Font.ttf.bak: ignored",
         "do not strip when path is only a filename prefix");

  const std::string boundary_path = "/tmp/font.ttf";
  expect(format_custom_font_open_error(boundary_path, 16, "small text", "Couldn't open /tmp/font.ttf: No such file") == "failed to open custom UI font '/tmp/font.ttf' for small text (16 pt): No such file",
         "strip strerror form at exact path boundary");
  expect(format_custom_font_open_error(boundary_path, 16, "small text", "Couldn't open /tmp/font.ttf") == "failed to open custom UI font '/tmp/font.ttf' for small text (16 pt): unknown error", "strip path-only form at exact path boundary");
  expect(format_custom_font_open_error(boundary_path, 16, "small text", "Couldn't open /tmp/font.ttf\r\n") == "failed to open custom UI font '/tmp/font.ttf' for small text (16 pt): unknown error", "strip path-only form with trailing CRLF");
  expect(format_custom_font_open_error(boundary_path, 16, "small text", "Couldn't open /tmp/font.ttf.backup: No such file") ==
             "failed to open custom UI font '/tmp/font.ttf' for small text (16 pt): Couldn't open /tmp/font.ttf.backup: No such file",
         "do not strip longer path sharing the same prefix");
}

static void expect_open_error_matches(const std::string& path, int point_size, const char* text_role, const std::string& label) {
  bool threw = false;
  try {
    (void)open_custom_font_file(path, point_size, text_role);
  } catch (const std::runtime_error& e) {
    threw = true;
    const std::string msg = e.what();
    expect(msg.find("failed to open custom UI font '" + path + "'") != std::string::npos, (label + ": prefix and path").c_str());
    expect(msg.find("for " + std::string(text_role)) != std::string::npos, (label + ": text role").c_str());
    expect(msg.find("(" + std::to_string(point_size) + " pt)") != std::string::npos, (label + ": point size").c_str());
    expect(msg.find(": ") != std::string::npos, (label + ": reason delimiter").c_str());
    expect(msg.find("Couldn't open " + path) == std::string::npos, (label + ": no duplicated SDL path prefix").c_str());
  }
  expect(threw, (label + ": expected runtime_error").c_str());
}

static void test_open_custom_font_file() {
  TempFontFile temp_font;

  TTF_Font* small = open_custom_font_file(temp_font.path(), 16, "small text");
  expect(small != nullptr, "open custom file at 16 pt");
  TTF_CloseFont(small);

  TTF_Font* large = open_custom_font_file(temp_font.path(), 24, "large text");
  expect(large != nullptr, "open custom file at 24 pt");
  TTF_CloseFont(large);

  expect_open_error_matches("/nonexistent/vc_font_test.ttf", 16, "small text", "missing custom file");
  expect_open_error_matches("sarsa", 16, "small text", "typo path sarsa");
  expect_open_error_matches("/path/with spaces/missing.ttf", 16, "small text", "missing custom file with spaces");
}

static void test_open_ui_font_at_size() {
  TTF_Font* scp = open_ui_font_at_size(FontSelection{FontMode::SourceCodePro, {}}, 16, "small text");
  expect(scp != nullptr, "open_ui_font_at_size Source Code Pro");
  TTF_CloseFont(scp);

  TTF_Font* auto_font = open_ui_font_at_size(FontSelection{FontMode::Auto, {}}, 16, "small text");
  expect(auto_font != nullptr, "open_ui_font_at_size Auto opens the bundled Source Code Pro");
  TTF_CloseFont(auto_font);

  TempFontFile temp_font;
  const FontSelection custom{FontMode::CustomFile, temp_font.path()};
  TTF_Font* custom_font = open_ui_font_at_size(custom, 16, "small text");
  expect(custom_font != nullptr, "open_ui_font_at_size custom file");
  TTF_CloseFont(custom_font);

  bool threw = false;
  try {
    (void)open_ui_font_at_size(FontSelection{FontMode::CustomFile, {}}, 16, "small text");
  } catch (const std::logic_error&) {
    threw = true;
  }
  expect(threw, "open_ui_font_at_size rejects empty custom path");

  bool missing_threw = false;
  try {
    (void)open_ui_font_at_size(FontSelection{FontMode::CustomFile, "/nonexistent/vc_font_test.ttf"}, 16, "small text");
  } catch (const std::runtime_error& e) {
    missing_threw = true;
    const std::string msg = e.what();
    expect(msg.find("failed to open custom UI font '/nonexistent/vc_font_test.ttf'") != std::string::npos, "open_ui_font_at_size missing custom file message");
    expect(msg.find("Couldn't open /nonexistent/vc_font_test.ttf") == std::string::npos, "open_ui_font_at_size no duplicated path");
  }
  expect(missing_threw, "open_ui_font_at_size missing custom file throws");
}

int main() {
  try {
    SdlTtfFixture fixture;
    (void)fixture;

    test_display_names();
    test_parse_font_selection();
    test_format_custom_font_open_error();
    test_open_custom_font_file();
    test_open_ui_font_at_size();
    {
      TempFontFile temp_font;
      test_platform_default_and_segoe_fallback(temp_font.path());
      test_open_interface_font(temp_font.path());
    }

    TTF_Font* probe = open_scp_probe();
    test_utf8_well_formed(probe);
    test_font_supports_utf8_text(probe);

    // Auto always selects Source Code Pro; the report only says what it cannot draw.
    AutoFontLabelReport report = inspect_auto_font_labels(probe, "first video.mp4", "second_video_2026.mkv");
    expect(!report.malformed_utf8 && !report.missing_glyphs, "auto Latin/Latin fully drawable");

    report = inspect_auto_font_labels(probe, "original.mp4", "比較テスト.mp4");
    expect(!report.malformed_utf8 && report.missing_glyphs, "auto Latin/CJK reports missing glyphs");

    report = inspect_auto_font_labels(probe, "普通话视频.mp4", "original.mp4");
    expect(!report.malformed_utf8 && report.missing_glyphs, "auto CJK/Latin reports missing glyphs");

    report = inspect_auto_font_labels(probe, "bad\xffname.mp4", "ok.mp4");
    expect(report.malformed_utf8 && !report.missing_glyphs, "auto malformed UTF-8 in left label");

    report = inspect_auto_font_labels(probe, "ok.mp4", "bad\xffname.mp4");
    expect(report.malformed_utf8 && !report.missing_glyphs, "auto malformed UTF-8 in right label");

    TTF_CloseFont(probe);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL unexpected exception: %s\n", e.what());
    return EXIT_FAILURE;
  }

  if (failures != 0) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return EXIT_FAILURE;
  }

  std::printf("All font selection tests passed\n");
  return EXIT_SUCCESS;
}
