// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
#include "holonight/config/shortcuts.h"

#include "holonight/config/path.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <toml++/toml.hpp>
#include <xkbcommon/xkbcommon.h>

namespace HoloNight::Config {
namespace {
template <class T>
Result<T> invalid(std::string message) {
  return Result<T>::failure({{ErrorCode::ValidationError, Severity::Error, std::move(message), {}, {}}});
}
bool safe(std::string_view text) {
  return !text.empty() && text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
                              std::string_view::npos;
}
using Strings = std::vector<std::string>;
bool strings(const toml::node_view<const toml::node>& node, Strings& out) {
  const auto* array = node.as_array();
  if (array == nullptr) {
    return false;
  }
  out.reserve(array->size());
  for (const auto& value : *array) {
    auto text = value.value_exact<std::string>();
    if (!text || text->find('\0') != std::string::npos) {
      return false;
    }
    out.push_back(std::move(*text));
  }
  return true;
}
std::string keyName(std::string_view input) {
  std::string key(input);
  std::ranges::transform(key, key.begin(), [](unsigned char character) { return std::tolower(character); });
  if (key == "enter") {
    key = "return";
  }
  if (key == "esc") {
    key = "escape";
  }
  if (key == "del") {
    key = "delete";
  }
  if (key == "pgup") {
    key = "page_up";
  }
  if (key == "pgdown") {
    key = "page_down";
  }
  return key;
}
}  // namespace
Result<std::filesystem::path> resolveShortcutsPath() {
  auto env = processEnvironment();
  env.erase("HOLONIGHT_APPEARANCE_FILE");
  auto path = resolveAppearancePath(env);
  if (path) {
    path.value->replace_filename("shortcuts.toml");
  }
  return path;
}
Result<std::string> normalizeShortcut(std::string_view input) {
  auto error = [] { return invalid<std::string>("Expected modifiers and one XKB key"); };
  std::set<std::string> modifiers;
  while (input.find('+') != std::string_view::npos) {
    auto end = input.find('+');
    std::string mod(input.substr(0, end));
    input.remove_prefix(end + 1);
    std::ranges::transform(mod, mod.begin(), [](unsigned char character) { return std::tolower(character); });
    if (mod == "mod4" || mod == "meta" || mod == "win") {
      mod = "super";
    }
    if (mod == "control") {
      mod = "ctrl";
    }
    if (mod == "mod1") {
      mod = "alt";
    }
    if (!modifiers.insert(mod).second) {
      return error();
    }
  }
  if (!safe(input)) {
    return error();
  }
  std::string result;
  for (std::string mod : {"super", "ctrl", "alt", "shift"}) {
    if (modifiers.erase(mod) != 0) {
      mod.front() = static_cast<char>(std::toupper(mod.front()));
      result += mod + "+";
    }
  }
  if (!modifiers.empty()) {
    return error();
  }
  const auto key = keyName(input);
  auto sym = xkb_keysym_from_name(key.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
  if (sym == 0 || sym == XKB_KEY_VoidSymbol || (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) ||
      sym == XKB_KEY_Num_Lock || sym == XKB_KEY_Mode_switch ||
      (sym >= XKB_KEY_ISO_Lock && sym <= XKB_KEY_ISO_Last_Group_Lock)) {
    return error();
  }
  std::array<char, 128> name{};
  if (xkb_keysym_get_name(xkb_keysym_to_lower(sym), name.data(), name.size()) <= 0 || !safe(name.data())) {
    return error();
  }
  return Result<std::string>::success(result + name.data());
}
Result<Strings> parseShortcutCommand(std::string_view command) {
  Strings argv;
  char quote = 0;
  bool escaped = false;
  bool active = false;
  std::string token;
  auto finish = [&] {
    if (active) {
      argv.push_back(token);
    }
    token.clear();
    active = false;
  };
  for (char character : command) {
    if (character == '\0' || character == '\n' || character == '\r') {
      return invalid<Strings>("Invalid command");
    }
    if (escaped) {
      token += character;
      escaped = false;
    } else if (character == '\\' && quote != '\'') {
      escaped = true;
    } else if (quote != '\0') {
      if (character == quote) {
        quote = 0;
      } else {
        token += character;
      }
    } else if (character == '\'' || character == '"') {
      quote = character;
    } else if (character == ' ' || character == '\t') {
      finish();
      continue;
    } else if (std::string_view("|;&<>").find(character) != std::string_view::npos) {
      return invalid<Strings>("Use sh -c with a quoted expression");
    } else {
      token += character;
    }
    active = true;
  }
  finish();
  if (escaped || quote != '\0' || argv.empty() || argv.front().empty()) {
    return invalid<Strings>("Expected a program and balanced quotes");
  }
  return Result<Strings>::success(std::move(argv));
}
namespace {
bool decodeAction(const toml::node& node, ShortcutProfile& profile, std::set<std::string>& assigned) {
  if (!node.is_table()) {
    return false;
  }
  const auto& row = *node.as_table();
  const auto action = row["id"].value_or(std::string{});
  Strings keys;
  if (!safe(action) || action.ends_with('.') || action.find("..") != std::string_view::npos || action.front() == '.' ||
      action.front() == '-' || profile.bindings.contains(action) || !strings(row["keys"], keys)) {
    return false;
  }
  auto& bindings = profile.bindings[action];
  for (auto& key : keys) {
    auto normalized = normalizeShortcut(key);
    if (!normalized || !assigned.insert(*normalized.value).second) {
      return false;
    }
    bindings.push_back(std::move(*normalized.value));
  }
  if (action.starts_with("custom.")) {
    auto& args = profile.commands[action];
    auto name = row["name"].value_or(std::string{});
    if (name.empty() || name.find('\0') != std::string_view::npos || !strings(row["argv"], args) || args.empty() ||
        args.front().empty() || row.size() != 4) {
      return false;
    }
    profile.names[action] = std::move(name);
  } else if (action.starts_with("app.") && action != "app.files" && action != "app.settings" &&
             action != "app.terminal") {
    auto desktop = row["desktop"].value_or(std::string{});
    if (!safe(desktop) || !desktop.ends_with(".desktop") || row.size() != 3) {
      return false;
    }
    profile.applications[action] = std::move(desktop);
  } else if (row.size() != 2) {
    return false;
  }
  return true;
}
}  // namespace
Result<ShortcutProfile> decodeShortcuts(const DocumentSnapshot& doc) {
  ShortcutProfile profile;
  if (!doc.revision.exists) {
    return Result<ShortcutProfile>::success(std::move(profile));
  }
  auto error = [] { return invalid<ShortcutProfile>("Invalid shortcut version, action, arguments or combination"); };
  try {
    const auto root = toml::parse(doc.revision.bytes);
    if (root.size() != 4 || root["version"].value_exact<std::int64_t>() != 1 || !root["enabled"].is_boolean() ||
        !root["actions"].is_array()) {
      return error();
    }
    profile.enabled = *root["enabled"].value<bool>();
    std::set<std::string> assigned;
    for (const auto& node : *root["actions"].as_array()) {
      if (!decodeAction(node, profile, assigned)) {
        return error();
      }
    }
    Strings approved;
    if (!strings(root["approved"], approved)) {
      return error();
    }
    for (auto& combo : approved) {
      auto normalized = normalizeShortcut(combo);
      if (!normalized || !assigned.contains(*normalized.value) || !profile.approved.insert(*normalized.value).second) {
        return error();
      }
    }
    return Result<ShortcutProfile>::success(std::move(profile));
  } catch (const toml::parse_error&) {
    return error();
  }
}
Result<ShortcutProfile> readShortcuts() {
  auto path = resolveShortcutsPath();
  if (!path) {
    return Result<ShortcutProfile>::failure(path.diagnostics);
  }
  auto doc = readDocument(*path.value);
  if (!doc) {
    return Result<ShortcutProfile>::failure(doc.diagnostics);
  }
  return decodeShortcuts(*doc.value);
}
StagedSaveResult stageShortcuts(const DocumentSnapshot& baseline, const ShortcutProfile& profile) {
  // Do not discard malformed or orphaned metadata when serializing values caller'text draft.
  const auto bound = [&](const auto& pair) { return profile.bindings.contains(pair.first); };
  if (!std::ranges::all_of(profile.applications, bound) || !std::ranges::all_of(profile.commands, bound) ||
      profile.names.size() != profile.commands.size() ||
      !std::ranges::all_of(profile.names, [&](const auto& pair) { return profile.commands.contains(pair.first); })) {
    StagedSaveResult rejected;
    rejected.result.status = SaveStatus::Invalid;
    rejected.result.diagnostics = invalid<ShortcutProfile>("Missing shortcut action or command name").diagnostics;
    return rejected;
  }
  toml::array actions;
  toml::array approved;
  auto arrayOf = [](const Strings& items) {
    toml::array values;
    for (const auto& item : items) {
      values.push_back(item);
    }
    return values;
  };
  for (const auto& [action, keys] : profile.bindings) {
    toml::table row{{"id", action}, {"keys", arrayOf(keys)}};
    row.is_inline(true);
    if (profile.applications.contains(action)) {
      row.insert("desktop", profile.applications.at(action));
    }
    if (profile.commands.contains(action)) {
      const auto& args = profile.commands.at(action);
      row.insert("argv", arrayOf(args));
      if (profile.names.contains(action)) {
        row.insert("name", profile.names.at(action));
      }
    }
    actions.push_back(std::move(row));
  }
  for (const auto& combo : profile.approved) {
    approved.push_back(combo);
  }
  auto aggregate = [](const toml::array& array) {
    std::ostringstream out;
    out << array;
    return AggregateValue{out.str()};
  };
  EditBatch edits;
  auto set = [&](std::string key, Value value) {
    edits.push_back({.key = {key}, .baseline = baseline.value({key}), .pending = std::move(value)});
  };
  set("version", std::int64_t{1});
  set("enabled", profile.enabled);
  set("actions", aggregate(actions));
  set("approved", aggregate(approved));
  DocumentSchema schema;
  schema.validate_domain = [](const DocumentSnapshot& doc) { return decodeShortcuts(doc).diagnostics; };
  return stageDocument(baseline.path, edits, schema);
}
}  // namespace HoloNight::Config
