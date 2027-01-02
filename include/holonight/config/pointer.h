// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "holonight/config/document.h"

namespace HoloNight::Config {
struct PointerTarget {
  std::string name;
  int vendor{}, product{};
  bool touchpad{};
  auto operator<=>(const PointerTarget&) const = default;
};
struct PointerSettings {
  bool shared{};
  std::string sway_identifier;
  std::map<std::string, Value> properties;
  bool operator==(const PointerSettings&) const = default;
};
using PointerProfile = std::map<PointerTarget, PointerSettings>;
Result<std::filesystem::path> resolvePointerPath();
Result<PointerProfile> decodePointer(const DocumentSnapshot& document);
Result<PointerProfile> readPointer();
StagedSaveResult stagePointer(const DocumentSnapshot& baseline, const PointerProfile& profile);
}  // namespace HoloNight::Config
