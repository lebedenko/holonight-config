#include "holonight/config/appearance_document.h"

#include "detail/appearance_internal.h"
#include "holonight/config/codec.h"

#include <algorithm>
#include <toml++/toml.hpp>

namespace HoloNight::Config {
namespace {
Diagnostic diagnostic(std::string message, const DocumentSnapshot& snapshot, Severity severity = Severity::Error,
                      ErrorCode code = ErrorCode::ValidationError) {
  return {
      .code = code,
      .severity = severity,
      .message = std::move(message),
      .path = snapshot.path,
      .position = std::nullopt,
  };
}

bool invalidType(const toml::node* known, const toml::node& node, bool optional_shape) {
  if (optional_shape || (known != nullptr && known->is_floating_point())) {
    return !node.is_number();
  }
  return known != nullptr && node.type() != known->type();
}

void overlay(toml::table& effective, const toml::table& incoming, const std::string& prefix,
             std::vector<Diagnostic>& notes, const DocumentSnapshot& snapshot) {
  for (const auto& [key, node] : incoming) {
    if (prefix.empty() && key.str() == "version") {
      continue;
    }
    auto report = [&](std::string message, Severity severity = Severity::Error) {
      auto note = diagnostic(std::move(message), snapshot, severity);
      note.position = SourcePosition{.line = node.source().begin.line, .column = node.source().begin.column};
      notes.push_back(std::move(note));
    };
    auto* known = effective.get(key.str());
    const std::string name = prefix + std::string{key.str()};
    // These optional shape values are absent from the default template.
    const bool optional_shape = prefix == "shape." && (key.str() == "base_radius" || key.str() == "base_chamfer");
    if ((known == nullptr) && !optional_shape) {
      report("unknown field " + name, Severity::Warning);
      continue;
    }
    if ((known != nullptr) && known->is_table()) {
      if (node.is_table()) {
        overlay(*known->as_table(), *node.as_table(), name + ".", notes, snapshot);
      } else {
        report("invalid table " + name);
      }
    } else {
      if (invalidType(known, node, optional_shape)) {
        report("invalid type for " + name);
      } else {
        effective.insert_or_assign(key.str(), node);
      }
    }
  }
}
const Result<toml::table>& defaultTable() {
  static const auto table = [] {
    auto encoded = serialize(defaults());
    if (!encoded) {
      return Result<toml::table>::failure(std::move(encoded.diagnostics));
    }
    return detail::parseTable(*encoded.value, {});
  }();
  return table;
}

Result<Appearance> decode(const DocumentSnapshot& snapshot, std::int64_t& version) {
  if (!snapshot.revision.exists) {
    return Result<Appearance>::success(defaults());
  }
  auto incoming = detail::parseTable(snapshot.revision.bytes, snapshot.path);
  if (!incoming) {
    return Result<Appearance>::failure(std::move(incoming.diagnostics));
  }
  const auto* node = incoming.value->get("version");
  if (node == nullptr || !node->is_integer()) {
    auto note = diagnostic("missing or invalid version", snapshot);
    if (node != nullptr) {
      note.position = SourcePosition{.line = node->source().begin.line, .column = node->source().begin.column};
    }
    return Result<Appearance>::failure({std::move(note)});
  }
  version = node->as_integer()->get();
  if (version == kDocumentVersion) {
    return detail::decodeTable(*incoming.value, snapshot.path);
  }
  if (version != kEditingDocumentVersion) {
    return Result<Appearance>::failure({
        diagnostic("unsupported appearance document version", snapshot, Severity::Error, ErrorCode::UnsupportedVersion),
    });
  }
  const auto& base = defaultTable();
  if (!base) {
    return Result<Appearance>::failure(base.diagnostics);
  }
  auto effective = *base.value;
  std::vector<Diagnostic> notes;
  overlay(effective, *incoming.value, "", notes, snapshot);
  if (std::ranges::any_of(notes, [](const auto& note) { return note.severity == Severity::Error; })) {
    return Result<Appearance>::failure(std::move(notes));
  }
  auto decoded = detail::decodeTable(effective, snapshot.path);
  decoded.diagnostics.insert(decoded.diagnostics.end(), notes.begin(), notes.end());
  return decoded;
}
}  // namespace

Result<AppearanceDocument> decodeAppearanceDocument(const DocumentSnapshot& snapshot) {
  std::int64_t version = kEditingDocumentVersion;
  auto parsed = decode(snapshot, version);
  if (!parsed) {
    return Result<AppearanceDocument>::failure(std::move(parsed.diagnostics));
  }
  return Result<AppearanceDocument>::success(
      {.snapshot = snapshot, .document_version = version, .appearance = std::move(*parsed.value)},
      std::move(parsed.diagnostics));
}

Result<AppearanceDocument> readAppearanceDocument(const std::filesystem::path& path) {
  auto snapshot = readDocument(path);
  if (!snapshot) {
    return Result<AppearanceDocument>::failure(std::move(snapshot.diagnostics));
  }
  return decodeAppearanceDocument(*snapshot.value);
}

DocumentSchema appearanceDocumentSchema() {
  DocumentSchema schema;
  static const auto snapshot = [] {
    auto encoded = serialize(defaults());
    if (!encoded) {
      return Result<DocumentSnapshot>::failure(std::move(encoded.diagnostics));
    }
    return parseDocument(*encoded.value);
  }();
  if (!snapshot) {
    schema.validate_domain = [](const DocumentSnapshot&) { return snapshot.diagnostics; };
    return schema;
  }
  schema.fields.reserve(snapshot.value->overrides.size() + 1);
  for (const auto& [key, entry] : snapshot.value->overrides) {
    if (key == KeyPath{"version"}) {
      continue;
    }
    schema.fields.push_back({
        .key = key,
        .default_value = entry.value,
        .description = "Shared appearance preference",
        .reload = ReloadPolicy::Live,
        .validate = {},
    });
  }
  schema.fields.push_back({
      .key = {"shape", "base_radius"},
      .default_value = std::nullopt,
      .description = "Optional base radius, 0–128",
      .reload = ReloadPolicy::Live,
      .validate = {},
  });
  schema.fields.push_back({
      .key = {"shape", "base_chamfer"},
      .default_value = std::nullopt,
      .description = "Optional base chamfer, 0–128",
      .reload = ReloadPolicy::Live,
      .validate = {},
  });
  // The domain decoder owns known-type, range and enum validation and unknown warnings.
  schema.validate_domain = [](const DocumentSnapshot& document) {
    std::int64_t version = kEditingDocumentVersion;
    return decode(document, version).diagnostics;
  };
  return schema;
}

SaveResult saveAppearanceDocument(const std::filesystem::path& path, const EditBatch& edits) {
  return stageAppearanceDocument(path, edits).result;
}

StagedSaveResult stageAppearanceDocument(const std::filesystem::path& path, const EditBatch& edits) {
  // Version is a reserved metadata edit. Caller edits cannot override it.
  const auto target = resolveDocumentTarget(path);
  if (!target) {
    StagedSaveResult failed;
    failed.result.status = SaveStatus::StorageFailure;
    failed.result.diagnostics = target.diagnostics;
    return failed;
  }
  auto current = readAppearanceDocument(*target.value);
  if (!current) {
    SaveResult result;
    result.diagnostics = std::move(current.diagnostics);
    result.status =
        std::ranges::any_of(result.diagnostics, [](const auto& item) { return item.code == ErrorCode::IoError; })
            ? SaveStatus::StorageFailure
            : SaveStatus::Invalid;
    return {.result = std::move(result), .previous = std::nullopt};
  }
  EditBatch batch = edits;
  if (std::ranges::any_of(batch, [](const Edit& edit) { return edit.key == KeyPath{"version"}; })) {
    SaveResult result;
    result.status = SaveStatus::Invalid;
    result.diagnostics.push_back(diagnostic("version is reserved document metadata", current.value->snapshot));
    return {.result = std::move(result), .previous = std::nullopt};
  }
  batch.push_back({
      .key = {"version"},
      .baseline = current.value->snapshot.value({"version"}),
      .pending = Value{kEditingDocumentVersion},
  });
  return stageDocument(path, batch, appearanceDocumentSchema());
}
}  // namespace HoloNight::Config
