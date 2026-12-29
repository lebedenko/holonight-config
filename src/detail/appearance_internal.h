#pragma once

#include "holonight/config/codec.h"

#include <toml++/toml.hpp>

namespace HoloNight::Config::detail {
Result<toml::table> parseTable(std::string_view document, const std::filesystem::path& source_path);
Result<Appearance> decodeTable(const toml::table& root, const std::filesystem::path& source_path);
}  // namespace HoloNight::Config::detail
