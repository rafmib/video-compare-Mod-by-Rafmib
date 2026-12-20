#include "update_manifest.h"
#include <cstdlib>
#include "version.h"

namespace {

class JsonParser {
 public:
  explicit JsonParser(const std::string& text) : text_(text) {}

  bool parse(JsonValue* out, std::string* error) {
    if (text_.compare(0, 3, "\xEF\xBB\xBF") == 0) {
      pos_ = 3;
    }
    if (!value(out, 0)) {
      *error = error_ + " (at character " + std::to_string(pos_) + ")";
      return false;
    }
    skip_space();
    if (pos_ != text_.size()) {
      *error = "Unexpected text after the document (at character " + std::to_string(pos_) + ")";
      return false;
    }
    return true;
  }

 private:
  bool fail(const std::string& message) {
    if (error_.empty()) {
      error_ = message;
    }
    return false;
  }

  void skip_space() {
    while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\r' || text_[pos_] == '\n')) {
      ++pos_;
    }
  }

  bool literal(const char* word) {
    size_t length = 0;
    while (word[length] != '\0') {
      ++length;
    }
    if (text_.compare(pos_, length, word) != 0) {
      return false;
    }
    pos_ += length;
    return true;
  }

  static void append_utf8(std::string* out, unsigned long code) {
    if (code < 0x80) {
      out->push_back(static_cast<char>(code));
    } else if (code < 0x800) {
      out->push_back(static_cast<char>(0xC0 | (code >> 6)));
      out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
      out->push_back(static_cast<char>(0xE0 | (code >> 12)));
      out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
      out->push_back(static_cast<char>(0xF0 | (code >> 18)));
      out->push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
  }

  bool hex4(unsigned long* code) {
    if (pos_ + 4 > text_.size()) {
      return fail("Bad \\u escape");
    }
    unsigned long value = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = text_[pos_ + static_cast<size_t>(i)];
      value <<= 4;
      if (ch >= '0' && ch <= '9') {
        value |= static_cast<unsigned long>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        value |= static_cast<unsigned long>(ch - 'a' + 10);
      } else if (ch >= 'A' && ch <= 'F') {
        value |= static_cast<unsigned long>(ch - 'A' + 10);
      } else {
        return fail("Bad \\u escape");
      }
    }
    pos_ += 4;
    *code = value;
    return true;
  }

  bool string_value(std::string* out) {
    ++pos_;  // the opening quote
    out->clear();
    while (pos_ < text_.size()) {
      const char ch = text_[pos_++];
      if (ch == '"') {
        return true;
      }
      if (static_cast<unsigned char>(ch) < 0x20) {
        return fail("Control character in a string");
      }
      if (ch != '\\') {
        out->push_back(ch);
        continue;
      }
      if (pos_ >= text_.size()) {
        break;
      }
      const char escape = text_[pos_++];
      switch (escape) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          unsigned long code = 0;
          if (!hex4(&code)) {
            return false;
          }
          if (code >= 0xD800 && code < 0xDC00) {
            unsigned long low = 0;
            if (text_.compare(pos_, 2, "\\u") != 0) {
              return fail("Unpaired surrogate");
            }
            pos_ += 2;
            if (!hex4(&low) || low < 0xDC00 || low > 0xDFFF) {
              return fail("Unpaired surrogate");
            }
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            return fail("Unpaired surrogate");
          }
          append_utf8(out, code);
          break;
        }
        default:
          return fail("Bad escape in a string");
      }
    }
    return fail("Unterminated string");
  }

  bool value(JsonValue* out, const int depth) {
    if (depth > 32) {
      return fail("Nesting is too deep");
    }
    skip_space();
    if (pos_ >= text_.size()) {
      return fail("Unexpected end of the document");
    }
    const char ch = text_[pos_];
    if (ch == '{') {
      out->type = JsonValue::Type::Object;
      ++pos_;
      skip_space();
      if (pos_ < text_.size() && text_[pos_] == '}') {
        ++pos_;
        return true;
      }
      while (true) {
        skip_space();
        if (pos_ >= text_.size() || text_[pos_] != '"') {
          return fail("A member name was expected");
        }
        std::string key;
        if (!string_value(&key)) {
          return false;
        }
        skip_space();
        if (pos_ >= text_.size() || text_[pos_] != ':') {
          return fail("':' was expected");
        }
        ++pos_;
        JsonValue member;
        if (!value(&member, depth + 1)) {
          return false;
        }
        out->members.emplace_back(std::move(key), std::move(member));
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < text_.size() && text_[pos_] == '}') {
          ++pos_;
          return true;
        }
        return fail("',' or '}' was expected");
      }
    }
    if (ch == '[') {
      out->type = JsonValue::Type::Array;
      ++pos_;
      skip_space();
      if (pos_ < text_.size() && text_[pos_] == ']') {
        ++pos_;
        return true;
      }
      while (true) {
        JsonValue item;
        if (!value(&item, depth + 1)) {
          return false;
        }
        out->items.push_back(std::move(item));
        skip_space();
        if (pos_ < text_.size() && text_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < text_.size() && text_[pos_] == ']') {
          ++pos_;
          return true;
        }
        return fail("',' or ']' was expected");
      }
    }
    if (ch == '"') {
      out->type = JsonValue::Type::String;
      return string_value(&out->text);
    }
    if (literal("true")) {
      out->type = JsonValue::Type::Bool;
      out->boolean = true;
      return true;
    }
    if (literal("false")) {
      out->type = JsonValue::Type::Bool;
      out->boolean = false;
      return true;
    }
    if (literal("null")) {
      out->type = JsonValue::Type::Null;
      return true;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      const char* begin = text_.c_str() + pos_;
      char* end = nullptr;
      const double number = std::strtod(begin, &end);
      if (end == begin) {
        return fail("A number was expected");
      }
      out->type = JsonValue::Type::Number;
      out->number = number;
      pos_ += static_cast<size_t>(end - begin);
      return true;
    }
    return fail("Unexpected character");
  }

  const std::string& text_;
  size_t pos_{0};
  std::string error_;
};

bool is_plain_zip_name(const std::string& name) {
  if (name.size() < 5 || name.size() > 200 || name.compare(name.size() - 4, 4, ".zip") != 0) {
    return false;
  }
  for (const char ch : name) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return name[0] != '.';
}

std::string lower_hex(const std::string& text) {
  std::string result;
  for (const char ch : text) {
    if (ch >= 'A' && ch <= 'F') {
      result.push_back(static_cast<char>(ch - 'A' + 'a'));
    } else if ((ch >= 'a' && ch <= 'f') || (ch >= '0' && ch <= '9')) {
      result.push_back(ch);
    } else {
      return std::string();
    }
  }
  return result;
}

bool read_package(const JsonValue& root, const char* key, const bool with_version, UpdatePackageInfo* out, std::string* error) {
  const JsonValue* node = root.find(key);
  if (node == nullptr || node->type != JsonValue::Type::Object) {
    *error = std::string("\"") + key + "\" is missing";
    return false;
  }
  out->file = node->string_or("file");
  const JsonValue* size = node->find("size");
  out->sha256 = lower_hex(node->string_or("sha256"));
  out->version = node->string_or("version");
  if (!is_plain_zip_name(out->file)) {
    *error = std::string("\"") + key + ".file\" is not a plain zip file name";
    return false;
  }
  if (size == nullptr || size->type != JsonValue::Type::Number || size->number < 1.0 || size->number > 4.0e9) {
    *error = std::string("\"") + key + ".size\" is missing or out of range";
    return false;
  }
  out->size = static_cast<unsigned long long>(size->number);
  if (out->sha256.size() != 64) {
    *error = std::string("\"") + key + ".sha256\" is not 64 hexadecimal digits";
    return false;
  }
  if (with_version && out->version.empty()) {
    *error = std::string("\"") + key + ".version\" is missing";
    return false;
  }
  return true;
}

}  // namespace

const JsonValue* JsonValue::find(const std::string& key) const {
  if (type != Type::Object) {
    return nullptr;
  }
  for (const auto& member : members) {
    if (member.first == key) {
      return &member.second;
    }
  }
  return nullptr;
}

std::string JsonValue::string_or(const std::string& key, const std::string& fallback) const {
  const JsonValue* node = find(key);
  return node != nullptr && node->type == Type::String ? node->text : fallback;
}

bool parse_json(const std::string& text, JsonValue* out, std::string* error) {
  JsonValue result;
  JsonParser parser(text);
  if (!parser.parse(&result, error)) {
    return false;
  }
  *out = std::move(result);
  return true;
}

bool parse_update_manifest(const std::string& text, UpdateManifest* out, std::string* error) {
  JsonValue root;
  if (!parse_json(text, &root, error)) {
    return false;
  }
  if (root.type != JsonValue::Type::Object) {
    *error = "update.json is not an object";
    return false;
  }
  const JsonValue* schema = root.find("schema");
  if (schema == nullptr || schema->type != JsonValue::Type::Number || schema->number != 1.0) {
    *error = "update.json has an unknown schema";
    return false;
  }
  UpdateManifest manifest;
  manifest.version = root.string_or("version");
  ParsedVersion parsed;
  if (!parse_version(manifest.version, parsed)) {
    *error = "update.json has no valid version";
    return false;
  }
  manifest.released = root.string_or("released");
  manifest.notes = root.string_or("notes");
  if (!read_package(root, "app", false, &manifest.app, error)) {
    return false;
  }
  if (root.find("ffmpeg") != nullptr) {
    if (!read_package(root, "ffmpeg", true, &manifest.ffmpeg, error)) {
      return false;
    }
    manifest.has_ffmpeg = true;
  }
  *out = manifest;
  return true;
}

bool parse_release_assets(const std::string& text, std::string* tag, std::vector<ReleaseAsset>* assets, std::string* error) {
  JsonValue root;
  if (!parse_json(text, &root, error)) {
    return false;
  }
  const JsonValue* list = root.find("assets");
  if (root.type != JsonValue::Type::Object || list == nullptr || list->type != JsonValue::Type::Array) {
    *error = "The release has no list of files";
    return false;
  }
  tag->assign(root.string_or("tag_name"));
  assets->clear();
  for (const JsonValue& item : list->items) {
    ReleaseAsset asset;
    asset.name = item.string_or("name");
    asset.url = item.string_or("browser_download_url");
    if (!asset.name.empty() && !asset.url.empty()) {
      assets->push_back(asset);
    }
  }
  return true;
}

const ReleaseAsset* find_release_asset(const std::vector<ReleaseAsset>& assets, const std::string& name) {
  for (const ReleaseAsset& asset : assets) {
    if (asset.name == name) {
      return &asset;
    }
  }
  return nullptr;
}

bool ffmpeg_version_matches(const std::string& installed, const std::string& package_version) {
  if (package_version.empty() || installed.compare(0, package_version.size(), package_version) != 0) {
    return false;
  }
  return installed.size() == package_version.size() || installed[package_version.size()] == '-';
}

// Removes the bold markers and the backquotes of a Markdown line; the text between backquotes is kept as it is.
static std::string without_inline_markers(const std::string& line) {
  std::string result;
  bool in_code = false;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '`') {
      in_code = !in_code;
    } else if (!in_code && line.compare(i, 2, "**") == 0) {
      ++i;
    } else {
      result += line[i];
    }
  }
  return result;
}

std::string summarize_release_notes(const std::string& notes, const size_t max_lines, const size_t max_chars) {
  std::string result;
  size_t lines = 0;
  size_t start = 0;
  bool more = false;
  while (start <= notes.size()) {
    size_t end = notes.find('\n', start);
    if (end == std::string::npos) {
      end = notes.size();
    }
    std::string line = notes.substr(start, end - start);
    start = end + 1;
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
      line.pop_back();
    }
    size_t first = 0;
    while (first < line.size() && (line[first] == '#' || line[first] == '*' || line[first] == '-' || line[first] == ' ' || line[first] == '\t' || line[first] == '>')) {
      ++first;
    }
    line = without_inline_markers(line.substr(first));
    if (line.empty()) {
      continue;
    }
    if (lines >= max_lines) {
      more = true;
      break;
    }
    if (line.size() > max_chars) {
      size_t cut = max_chars > 3 ? max_chars - 3 : 0;
      while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) {
        --cut;  // do not cut a UTF-8 sequence
      }
      line = line.substr(0, cut) + "...";
    }
    result += (lines > 0 ? "\n" : "") + line;
    ++lines;
  }
  if (more) {
    result += "\n...";
  }
  return result;
}

bool update_check_due(const long long last_check, const long long now) {
  const long long day = 24LL * 60 * 60;
  if (last_check <= 0) {
    return true;
  }
  if (last_check > now + day) {
    return true;  // the clock went back: do not wait for a date that will not come
  }
  return now - last_check >= day;
}
