#pragma once

#include "holonight/config/document.h"

#include <toml++/toml.hpp>

namespace HoloNight::Config::detail {
struct Replacement {
  SourceSpan span;
  std::string text;
};

Result<DocumentSnapshot> parseSnapshot(std::string_view bytes, const std::filesystem::path& path, toml::table& table);
Result<DocumentRevision> readRevision(const std::filesystem::path& path);
Diagnostic error(std::string message, const std::filesystem::path& path = {});
std::string encode(const Value& value);
Value valueOf(const toml::node& node);
std::optional<SourceSpan> assignment(std::string_view bytes, SourceSpan value);
const Value* findValue(const DocumentSnapshot& doc, const KeyPath& key);
const Value* pointer(const std::optional<Value>& value);
bool equivalent(const Value* left, const Value* right);
bool sameFields(const TableFields& left, const TableFields& right);
bool hasErrors(const std::vector<Diagnostic>& diagnostics);
std::string keyText(const KeyPath& path);
std::optional<KeyPath> headerPath(std::string_view statement);
}  // namespace HoloNight::Config::detail
