// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
#pragma once
#include "holonight/config/document.h"

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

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
[[nodiscard]] Result<std::filesystem::path> resolveShortcutsPath();
[[nodiscard]] Result<ShortcutProfile> decodeShortcuts(const DocumentSnapshot& doc);
[[nodiscard]] Result<ShortcutProfile> readShortcuts();
[[nodiscard]] Result<std::string> normalizeShortcut(std::string_view input);
[[nodiscard]] Result<std::vector<std::string>> parseShortcutCommand(std::string_view command);
[[nodiscard]] StagedSaveResult stageShortcuts(const DocumentSnapshot& baseline, const ShortcutProfile& profile);
}  // namespace HoloNight::Config
