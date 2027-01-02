// SPDX-License-Identifier: GPL-3.0-or-later
#include "holonight/config/pointer.h"

#include "holonight/config/path.h"

#include <algorithm>
#include <sstream>
#include <toml++/toml.hpp>

namespace HoloNight::Config {
namespace {
Result<PointerProfile> invalid() {
  return Result<PointerProfile>::failure(
      {{ErrorCode::ValidationError, Severity::Error, "Invalid pointer.toml device or property", {}, {}}});
}
bool valid(const std::string& key, const Value& value, bool pad) {
  if (const auto* number = std::get_if<double>(&value)) {
    return (key == "pointerSpeed" && *number >= -1 && *number <= 1) ||
           (key == "scrollFactor" && *number >= 0.1 && *number <= 3);
  }
  if (const auto* choice = std::get_if<std::string>(&value)) {
    return (key == "accelProfile" && (*choice == "adaptive" || *choice == "flat")) ||
           (pad && key == "scrollMethod" && (*choice == "twofinger" || *choice == "edge")) ||
           (pad && key == "clickMethod" && (*choice == "buttonAreas" || *choice == "clickfinger"));
  }
  return std::holds_alternative<bool>(value) && (key == "naturalScroll" || key == "leftHanded" ||
                                                 (pad && (key == "tap" || key == "tapAndDrag" || key == "dragLock" ||
                                                          key == "disableWhileTyping" || key == "threeFingerDrag")));
}
}  // namespace
Result<std::filesystem::path> resolvePointerPath() {
  auto env = processEnvironment();
  env.erase("HOLONIGHT_APPEARANCE_FILE");
  auto path = resolveAppearancePath(env);
  if (path) path.value->replace_filename("pointer.toml");
  return path;
}
Result<PointerProfile> decodePointer(const DocumentSnapshot& doc) {
  PointerProfile profile;
  if (!doc.revision.exists) return Result<PointerProfile>::success({});
  if (doc.overrides.size() != 2 || doc.value({"version"}) != Value{std::int64_t{1}}) return invalid();
  auto entries = tableEntries(doc, {"devices"});
  if (!entries || !doc.value({"devices"})) return invalid();
  for (auto row : *entries.value) {
    auto take = [&]<typename T>(const char* key, T& out) {
      auto node = row.extract(KeyPath{key});
      if (node.empty()) return false;
      auto* field = std::get_if<T>(&node.mapped());
      if (!field) return false;
      out = *field;
      return true;
    };
    PointerTarget id;
    PointerSettings settings;
    std::int64_t vendor{}, product{};
    if (!take("name", id.name) || id.name.empty() || id.name.size() > 512 ||
        std::ranges::any_of(id.name, [](unsigned char ch) { return ch < 32 || ch == 127; }) ||
        !take("vendor", vendor) || vendor < 0 || vendor > 65535 || !take("product", product) || product < 0 ||
        product > 65535 || !take("touchpad", id.touchpad) || !take("shared", settings.shared) || row.empty())
      return invalid();
    id.vendor = static_cast<int>(vendor);
    id.product = static_cast<int>(product);
    if (row.contains({"swayIdentifier"})) {
      const auto prefix = std::to_string(vendor) + ":" + std::to_string(product) + ":";
      if (!take("swayIdentifier", settings.sway_identifier) || !settings.sway_identifier.starts_with(prefix) ||
          settings.sway_identifier.size() <= prefix.size() || settings.sway_identifier.size() > 544 ||
          std::ranges::any_of(settings.sway_identifier, [](unsigned char c) { return c < 32 || c == 127; }))
        return invalid();
    }
    if (row.empty()) return invalid();
    for (const auto& [key, value] : row) {
      if (key.size() != 1 || !valid(key.front(), value, id.touchpad)) return invalid();
      settings.properties.emplace(key.front(), value);
    }
    if (!profile.emplace(id, settings).second) return invalid();
  }
  return Result<PointerProfile>::success(std::move(profile));
}
Result<PointerProfile> readPointer() {
  auto path = resolvePointerPath();
  if (!path) return Result<PointerProfile>::failure(path.diagnostics);
  auto doc = readDocument(*path.value);
  return doc ? decodePointer(*doc.value) : Result<PointerProfile>::failure(doc.diagnostics);
}
StagedSaveResult stagePointer(const DocumentSnapshot& baseline, const PointerProfile& profile) {
  toml::array devices;
  for (const auto& [id, settings] : profile) {
    toml::table row{{"name", id.name},
                    {"vendor", id.vendor},
                    {"product", id.product},
                    {"touchpad", id.touchpad},
                    {"shared", settings.shared}};
    row.is_inline(true);
    if (!settings.sway_identifier.empty()) row.insert("swayIdentifier", settings.sway_identifier);
    for (const auto& [key, value] : settings.properties) {
      if (!valid(key, value, id.touchpad)) {
        StagedSaveResult rejected;
        rejected.result.status = SaveStatus::Invalid;
        return rejected;
      }
      if (auto* number = std::get_if<double>(&value))
        row.insert(key, *number);
      else if (auto* choice = std::get_if<std::string>(&value))
        row.insert(key, *choice);
      else
        row.insert(key, std::get<bool>(value));
    }
    devices.push_back(std::move(row));
  }
  std::ostringstream out;
  out << devices;
  DocumentSchema schema;
  schema.validate_domain = [](const DocumentSnapshot& doc) { return decodePointer(doc).diagnostics; };
  return stageDocument(baseline.path,
                       {{{"version"}, baseline.value({"version"}), std::int64_t{1}},
                        {{"devices"}, baseline.value({"devices"}), AggregateValue{out.str()}}},
                       schema);
}
}  // namespace HoloNight::Config
