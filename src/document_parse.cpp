#include "detail/document_internal.h"
#include "detail/source_index.h"
#include "holonight/config/limits.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>

namespace HoloNight::Config {
using detail::error;
using detail::SourceIndex;
namespace detail {
Value valueOf(const toml::node& node) {
  if (node.is_boolean()) {
    return *node.value<bool>();
  }
  if (node.is_integer()) {
    return *node.value<std::int64_t>();
  }
  if (node.is_floating_point()) {
    return *node.value<double>();
  }
  if (node.is_string()) {
    return *node.value<std::string>();
  }
  std::ostringstream output;
  // JSON would lose TOML dates/types; use canonical TOML formatting for aggregates.
  output << toml::toml_formatter{node};
  return AggregateValue{output.str()};
}

std::optional<SourceSpan> assignment(std::string_view bytes, SourceSpan value) {
  const auto previous_newline = value.begin == 0 ? std::string_view::npos : bytes.rfind('\n', value.begin - 1);
  const std::size_t line = previous_newline == std::string_view::npos ? contentStart(bytes) : previous_newline + 1;
  char quote = 0;
  bool escape = false;
  std::size_t equal = std::string_view::npos;
  // Only an assignment key may precede the selected value on this line.
  for (std::size_t i = line; i < value.begin; ++i) {
    const char character = bytes[i];
    if (quote != 0) {
      if (escape) {
        escape = false;
      } else if (quote == '"' && character == '\\') {
        escape = true;
      } else if (character == quote) {
        quote = 0;
      }
    } else if (character == '\'' || character == '"') {
      quote = character;
    } else if (character == '=') {
      if (equal != std::string_view::npos) {
        return std::nullopt;
      }
      equal = i;
    } else if (character == '{' || character == '[' || character == ',' || character == '#') {
      return std::nullopt;
    }
  }
  if (equal == std::string_view::npos) {
    return std::nullopt;
  }
  return SourceSpan{.begin = line, .end = value.end};
}

void collect(const toml::table& table, const KeyPath& prefix, DocumentSnapshot& snapshot, const SourceIndex& index) {
  for (const auto& [key, node] : table) {
    auto path = prefix;
    path.emplace_back(key.str());
    if (node.is_table() && !node.as_table()->is_inline()) {
      collect(*node.as_table(), path, snapshot, index);
      continue;
    }
    const auto source = node.source();
    const SourceSpan span{
        .begin = index.offset(source.begin),
        .end = index.offset(source.end),
    };
    snapshot.overrides.emplace(
        path, DocumentEntry{
                  .value = valueOf(node),
                  .source = span,
                  .assignment = table.is_inline() ? std::nullopt : assignment(snapshot.revision.bytes, span),
              });
    if (node.is_table()) {
      collect(*node.as_table(), path, snapshot, index);
    }
  }
}

}  // namespace detail
Result<DocumentSnapshot> parseDocument(std::string_view bytes, const std::filesystem::path& path) {
  toml::table root;
  return detail::parseSnapshot(bytes, path, root);
}

Result<DocumentSnapshot> detail::parseSnapshot(std::string_view bytes, const std::filesystem::path& path,
                                               toml::table& table) {
  if (bytes.size() > kMaximumDocumentBytes) {
    auto diagnostic = error("document exceeds 65536 bytes", path);
    diagnostic.code = ErrorCode::TooLarge;
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
  try {
    table = toml::parse(bytes, path.string());
    DocumentSnapshot result{.path = path, .revision = {.exists = true, .bytes = std::string{bytes}}, .overrides = {}};
    detail::collect(table, {}, result, SourceIndex{bytes});
    return Result<DocumentSnapshot>::success(std::move(result));
  } catch (const toml::parse_error& failure) {
    auto diagnostic = error(std::string{failure.description()}, path);
    diagnostic.code = ErrorCode::SyntaxError;
    diagnostic.position = SourcePosition{.line = failure.source().begin.line, .column = failure.source().begin.column};
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
}

Result<DocumentSnapshot> readDocument(const std::filesystem::path& path) {
  auto revision = detail::readRevision(path);
  if (!revision) {
    return Result<DocumentSnapshot>::failure(std::move(revision.diagnostics));
  }
  if (!revision.value->exists) {
    DocumentSnapshot missing;
    missing.path = path;
    return Result<DocumentSnapshot>::success(std::move(missing));
  }
  return parseDocument(revision.value->bytes, path);
}

Result<DocumentRevision> detail::readRevision(const std::filesystem::path& path) {
  std::error_code failure;
  const auto status = std::filesystem::status(path, failure);
  if (status.type() == std::filesystem::file_type::not_found &&
      (!failure || failure == std::errc::no_such_file_or_directory)) {
    // Dangling symlinks are storage errors, not missing configuration files.
    std::error_code link_error;
    if (!std::filesystem::is_symlink(std::filesystem::symlink_status(path, link_error))) {
      return Result<DocumentRevision>::success({});
    }
  }
  if (failure || !std::filesystem::is_regular_file(status)) {
    auto diagnostic = error("configuration is not a readable regular file", path);
    diagnostic.code = ErrorCode::IoError;
    return Result<DocumentRevision>::failure({std::move(diagnostic)});
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    auto diagnostic = error("cannot open configuration file", path);
    diagnostic.code = ErrorCode::IoError;
    return Result<DocumentRevision>::failure({std::move(diagnostic)});
  }
  std::string bytes;
  std::array<char, 8192> buffer{};
  while (input && bytes.size() <= kMaximumDocumentBytes) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    bytes.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
  }
  if (input.bad()) {
    auto diagnostic = error("cannot read configuration file", path);
    diagnostic.code = ErrorCode::IoError;
    return Result<DocumentRevision>::failure({std::move(diagnostic)});
  }
  if (bytes.size() > kMaximumDocumentBytes) {
    auto diagnostic = error("document exceeds 65536 bytes", path);
    diagnostic.code = ErrorCode::TooLarge;
    return Result<DocumentRevision>::failure({std::move(diagnostic)});
  }
  return Result<DocumentRevision>::success({.exists = true, .bytes = std::move(bytes)});
}

}  // namespace HoloNight::Config
