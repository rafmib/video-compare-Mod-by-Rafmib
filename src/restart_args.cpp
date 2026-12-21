#include "restart_args.h"
#include <cstring>

namespace {

const argagg::definition* find_long(const argagg::parser& parser, const std::string& flag) {
  for (const argagg::definition& definition : parser.definitions) {
    for (const std::string& f : definition.flags) {
      if (f == flag) {
        return &definition;
      }
    }
  }
  return nullptr;
}

const argagg::definition* find_short(const argagg::parser& parser, const char letter) {
  const char flag[3] = {'-', letter, '\0'};
  return find_long(parser, flag);
}

// argagg's test for a flag-like token (cmd_line_arg_is_option_flag).
bool looks_like_flag(const std::string& token) {
  return argagg::cmd_line_arg_is_option_flag(token.c_str());
}

}  // namespace

std::vector<std::string> drop_options(const std::vector<std::string>& tokens, const argagg::parser& parser, const std::set<std::string>& option_names) {
  std::vector<std::string> kept;
  kept.reserve(tokens.size());
  bool positional_only = false;
  for (size_t i = 0; i < tokens.size(); ++i) {
    const std::string& token = tokens[i];
    if (positional_only || !looks_like_flag(token)) {
      if (!positional_only && token == "--") {
        positional_only = true;
      }
      kept.push_back(token);
      continue;
    }

    if (token[1] == '-') {
      // A long flag, maybe with "=value".
      const size_t equal = token.find('=');
      const argagg::definition* definition = find_long(parser, token.substr(0, equal));
      if (definition == nullptr) {
        kept.push_back(token);
        continue;
      }
      const bool drop = option_names.count(definition->name) != 0;
      const bool takes_next = definition->num_args > 0 && equal == std::string::npos;
      if (!drop) {
        kept.push_back(token);
        if (takes_next && i + 1 < tokens.size()) {
          kept.push_back(tokens[++i]);
        }
      } else if (takes_next) {
        ++i;  // its value goes too
      }
      continue;
    }

    // One short flag or a group of them; an option that takes a value ends the group, with the rest of the token or the next token.
    std::string rebuilt = "-";
    bool next_is_value = false;
    bool next_value_dropped = false;
    bool unknown = false;
    for (size_t k = 1; k < token.size(); ++k) {
      const argagg::definition* definition = find_short(parser, token[k]);
      if (definition == nullptr) {
        unknown = true;
        break;
      }
      const bool drop = option_names.count(definition->name) != 0;
      if (definition->num_args > 0) {
        if (k == token.size() - 1) {
          next_is_value = true;
          next_value_dropped = drop;
          if (!drop) {
            rebuilt.push_back(token[k]);
          }
        } else if (!drop) {
          rebuilt += token.substr(k);
        }
        break;
      }
      if (!drop) {
        rebuilt.push_back(token[k]);
      }
    }
    if (unknown) {
      kept.push_back(token);
      continue;
    }
    if (rebuilt.size() > 1) {
      kept.push_back(rebuilt);
    }
    if (next_is_value && i + 1 < tokens.size()) {
      ++i;
      if (!next_value_dropped) {
        kept.push_back(tokens[i]);
      }
    }
  }
  return kept;
}

std::set<std::string> restart_option_names(const std::string& settings_key, const argagg::parser& parser) {
  std::set<std::string> names;
  for (const SettingsKeySpec& spec : settings_keys()) {
    if (settings_key != spec.key) {
      continue;
    }
    const argagg::definition* definition = find_long(parser, spec.option);
    if (definition != nullptr) {
      names.insert(definition->name);
    }
  }
  if (names.empty()) {
    return names;
  }
  // Options that set the same thing as the key, by their definition names in main.cpp.
  if (settings_key == "hwaccel") {
    names.insert("left-hwaccel");
    names.insert("right-hwaccel");
  } else if (settings_key == "auto-crop") {
    names.insert("disable-auto-crop");
  } else if (settings_key == "high-dpi") {
    names.insert("high-dpi");
    names.insert("no-high-dpi");
  }
  return names;
}

std::vector<std::string> appended_setting_tokens(const SettingsStore& store, const std::set<std::string>& changed_keys) {
  std::set<std::string> skip;
  for (const SettingsKeySpec& spec : settings_keys()) {
    if (changed_keys.count(spec.key) == 0) {
      skip.insert(spec.key);
    }
  }
  // The window size tokens hang on "window-size-at-start" (a launch-only setting, never part of a restart).
  skip.insert("window-size-at-start");
  return store.to_command_line_tokens(skip);
}

std::vector<std::string> rebuild_restart_tokens(const std::vector<std::string>& tokens, const argagg::parser& parser, const SettingsStore& store, const std::set<std::string>& changed_keys) {
  std::set<std::string> names;
  for (const std::string& key : changed_keys) {
    const std::set<std::string> key_names = restart_option_names(key, parser);
    names.insert(key_names.begin(), key_names.end());
  }
  const std::vector<std::string> appended = appended_setting_tokens(store, changed_keys);
  for (const std::string& token : appended) {
    // The on-demand history and auto-loop exclude each other (main.cpp stops on both): the appended choice drops the other one.
    if (token == "--frame-buffer-on-demand") {
      names.insert("auto-loop-mode");
    } else if (token == "--auto-loop-mode") {
      names.insert("frame-buffer-on-demand");
    }
  }
  std::vector<std::string> result = drop_options(tokens, parser, names);
  // Before a "--" that ends the options, or they would be read as file names.
  auto end_of_options = result.end();
  for (auto it = result.begin(); it != result.end(); ++it) {
    if (*it == "--") {
      end_of_options = it;
      break;
    }
  }
  result.insert(end_of_options, appended.begin(), appended.end());
  return result;
}
