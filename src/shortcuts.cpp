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
bool safe(std::string_view s) {
  return !s.empty() &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == s.npos;
}
using Strings = std::vector<std::string>;
bool strings(const toml::node_view<const toml::node>& node, Strings& out) {
  const auto* array = node.as_array();
  if (!array) return false;
  for (const auto& value : *array) {
    auto s = value.value_exact<std::string>();
    if (!s || s->find('\0') != s->npos) return false;
    out.push_back(*s);
  }
  return true;
}
}  // namespace
Result<std::filesystem::path> resolveShortcutsPath() {
  auto env = processEnvironment();
  env.erase("HOLONIGHT_APPEARANCE_FILE");
  auto path = resolveAppearancePath(env);
  if (path) path.value->replace_filename("shortcuts.toml");
  return path;
}
Result<std::string> normalizeShortcut(std::string_view input) {
  auto error = [] { return invalid<std::string>("Expected modifiers and one XKB key"); };
  std::set<std::string> modifiers;
  while (input.find('+') != input.npos) {
    auto end = input.find('+');
    std::string mod(input.substr(0, end));
    input.remove_prefix(end + 1);
    std::ranges::transform(mod, mod.begin(), [](unsigned char c) { return std::tolower(c); });
    if (mod == "mod4" || mod == "meta" || mod == "win") mod = "super";
    if (mod == "control") mod = "ctrl";
    if (mod == "mod1") mod = "alt";
    if (!modifiers.insert(mod).second) return error();
  }
  if (!safe(input)) return error();
  std::string result;
  for (std::string mod : {"super", "ctrl", "alt", "shift"}) {
    if (modifiers.erase(mod)) {
      mod.front() = static_cast<char>(std::toupper(mod.front()));
      result += mod + "+";
    }
  }
  if (!modifiers.empty()) return error();
  std::string key(input);
  std::ranges::transform(key, key.begin(), [](unsigned char c) { return std::tolower(c); });
  if (key == "enter") key = "return";
  if (key == "esc") key = "escape";
  if (key == "del") key = "delete";
  if (key == "pgup") key = "page_up";
  if (key == "pgdown") key = "page_down";
  auto sym = xkb_keysym_from_name(key.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
  if (!sym || sym == XKB_KEY_VoidSymbol || (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) ||
      sym == XKB_KEY_Num_Lock || sym == XKB_KEY_Mode_switch ||
      (sym >= XKB_KEY_ISO_Lock && sym <= XKB_KEY_ISO_Last_Group_Lock))
    return error();
  std::array<char, 128> name{};
  if (xkb_keysym_get_name(xkb_keysym_to_lower(sym), name.data(), name.size()) <= 0 || !safe(name.data()))
    return error();
  return Result<std::string>::success(result + name.data());
}
Result<Strings> parseShortcutCommand(std::string_view command) {
  Strings argv;
  char quote = 0;
  bool escaped = false, active = false;
  std::string token;
  auto finish = [&] {
    if (active) argv.push_back(token);
    token.clear();
    active = false;
  };
  for (char c : command) {
    if (!c || c == '\n' || c == '\r') return invalid<Strings>("Invalid command");
    if (escaped) {
      token += c;
      escaped = false;
    } else if (c == '\\' && quote != '\'')
      escaped = true;
    else if (quote) {
      if (c == quote)
        quote = 0;
      else
        token += c;
    } else if (c == '\'' || c == '"')
      quote = c;
    else if (c == ' ' || c == '\t') {
      finish();
      continue;
    } else if (std::string_view("|;&<>").find(c) != command.npos)
      return invalid<Strings>("Use sh -c with a quoted expression");
    else
      token += c;
    active = true;
  }
  finish();
  if (escaped || quote || argv.empty() || argv.front().empty())
    return invalid<Strings>("Expected a program and balanced quotes");
  return Result<Strings>::success(std::move(argv));
}
Result<ShortcutProfile> decodeShortcuts(const DocumentSnapshot& doc) {
  ShortcutProfile p;
  if (!doc.revision.exists) return Result<ShortcutProfile>::success(std::move(p));
  auto error = [] { return invalid<ShortcutProfile>("Invalid shortcut version, action, arguments or combination"); };
  try {
    const auto root = toml::parse(doc.revision.bytes);
    if (root.size() != 4 || root["version"].value_exact<std::int64_t>() != 1 || !root["enabled"].is_boolean() ||
        !root["actions"].is_array())
      return error();
    p.enabled = *root["enabled"].value<bool>();
    std::set<std::string> assigned;
    for (const auto& node : *root["actions"].as_array()) {
      if (!node.is_table()) return error();
      const auto& row = *node.as_table();
      const auto id = row["id"].value_or(std::string{});
      Strings keys;
      if (!safe(id) || id.ends_with(".") || id.find("..") != id.npos || id.front() == '.' || id.front() == '-' ||
          p.bindings.contains(id) || !strings(row["keys"], keys))
        return error();
      auto& bindings = p.bindings[id];
      for (auto& key : keys) {
        auto normalized = normalizeShortcut(key);
        if (!normalized || !assigned.insert(*normalized.value).second) return error();
        bindings.push_back(*normalized.value);
      }
      if (id.starts_with("custom.")) {
        auto& args = p.commands[id];
        auto name = row["name"].value_or(std::string{});
        if (name.empty() || name.find('\0') != name.npos || !strings(row["argv"], args) || args.empty() ||
            args.front().empty() || row.size() != 4)
          return error();
        p.names[id] = name;
      } else if (id.starts_with("app.") && id != "app.files" && id != "app.settings" && id != "app.terminal") {
        auto desktop = row["desktop"].value_or(std::string{});
        if (!safe(desktop) || !desktop.ends_with(".desktop") || row.size() != 3) return error();
        p.applications[id] = desktop;
      } else if (row.size() != 2)
        return error();
    }
    Strings approved;
    if (!strings(root["approved"], approved)) return error();
    for (auto& combo : approved) {
      auto normalized = normalizeShortcut(combo);
      if (!normalized || !assigned.contains(*normalized.value) || !p.approved.insert(*normalized.value).second)
        return error();
    }
    return Result<ShortcutProfile>::success(std::move(p));
  } catch (const toml::parse_error&) {
    return error();
  }
}
Result<ShortcutProfile> readShortcuts() {
  auto path = resolveShortcutsPath();
  if (!path) return Result<ShortcutProfile>::failure(path.diagnostics);
  auto doc = readDocument(*path.value);
  if (!doc) return Result<ShortcutProfile>::failure(doc.diagnostics);
  return decodeShortcuts(*doc.value);
}
StagedSaveResult stageShortcuts(const DocumentSnapshot& baseline, const ShortcutProfile& p) {
  // Do not discard malformed or orphaned metadata when serializing a caller's draft.
  const auto bound = [&](const auto& pair) { return p.bindings.contains(pair.first); };
  if (!std::ranges::all_of(p.applications, bound) || !std::ranges::all_of(p.commands, bound) ||
      p.names.size() != p.commands.size() ||
      !std::ranges::all_of(p.names, [&](const auto& pair) { return p.commands.contains(pair.first); })) {
    StagedSaveResult rejected;
    rejected.result.status = SaveStatus::Invalid;
    rejected.result.diagnostics = invalid<ShortcutProfile>("Missing shortcut action or command name").diagnostics;
    return rejected;
  }
  toml::array actions, approved;
  auto arrayOf = [](const Strings& items) {
    toml::array a;
    for (const auto& item : items) a.push_back(item);
    return a;
  };
  for (const auto& [id, keys] : p.bindings) {
    toml::table row{{"id", id}, {"keys", arrayOf(keys)}};
    row.is_inline(true);
    if (p.applications.contains(id)) row.insert("desktop", p.applications.at(id));
    if (p.commands.contains(id)) {
      const auto& args = p.commands.at(id);
      row.insert("argv", arrayOf(args));
      if (p.names.contains(id)) row.insert("name", p.names.at(id));
    }
    actions.push_back(std::move(row));
  }
  for (const auto& combo : p.approved) approved.push_back(combo);
  auto aggregate = [](const toml::array& array) {
    std::ostringstream out;
    out << array;
    return AggregateValue{out.str()};
  };
  EditBatch edits;
  auto set = [&](std::string key, Value value) { edits.push_back({{key}, baseline.value({key}), std::move(value)}); };
  set("version", std::int64_t{1});
  set("enabled", p.enabled);
  set("actions", aggregate(actions));
  set("approved", aggregate(approved));
  DocumentSchema schema;
  schema.validate_domain = [](const DocumentSnapshot& doc) { return decodeShortcuts(doc).diagnostics; };
  return stageDocument(baseline.path, edits, schema);
}
}  // namespace HoloNight::Config
