// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
#pragma once
#include "holonight/config/document.h"

#include <set>
namespace HoloNight::Config {
struct ShortcutProfile {
  bool enabled = false;
  // Canonical combinations such as Super+Ctrl+Alt+Shift+a or Super+Return.
  std::map<std::string, std::vector<std::string>> bindings;
  std::set<std::string> approved;
  std::map<std::string, std::string> applications;           // action id -> desktop ID
  std::map<std::string, std::vector<std::string>> commands;  // action id -> argv
  std::map<std::string, std::string> names;
  bool operator==(const ShortcutProfile&) const = default;
};
Result<std::filesystem::path> resolveShortcutsPath();
Result<ShortcutProfile> decodeShortcuts(const DocumentSnapshot&);
Result<ShortcutProfile> readShortcuts();
Result<std::string> normalizeShortcut(std::string_view);
Result<std::vector<std::string>> parseShortcutCommand(std::string_view);
StagedSaveResult stageShortcuts(const DocumentSnapshot&, const ShortcutProfile&);
}  // namespace HoloNight::Config
