#pragma once

#include "holonight/config/result.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace HoloNight::Config {

using KeyPath = std::vector<std::string>;
// Aggregate literals are parsed by toml++; arrays/AoT are one conflict value.
struct AggregateValue {
  std::string toml;
  bool operator==(const AggregateValue&) const = default;
};
using Value = std::variant<bool, std::int64_t, double, std::string, AggregateValue>;

struct SourceSpan {
  std::size_t begin{};
  std::size_t end{};
  bool operator==(const SourceSpan&) const = default;
};
struct DocumentEntry {
  Value value;
  SourceSpan source;
  std::optional<SourceSpan> assignment;
};
struct DocumentRevision {
  bool exists{false};
  // Exact content comparison avoids hash collisions and distinguishes empty/missing.
  std::string bytes;
  bool operator==(const DocumentRevision&) const = default;
};
// Manual snapshots must keep existence, bytes, override values and byte spans consistent.
// Prefer parseDocument() or readDocument() to construct them.
struct DocumentSnapshot {
  std::filesystem::path path;
  DocumentRevision revision;
  std::map<KeyPath, DocumentEntry> overrides;
  [[nodiscard]] std::optional<Value> value(const KeyPath& key) const;
};

enum class ReloadPolicy : std::uint8_t { Live, Restart };
struct SchemaField {
  KeyPath key;
  std::optional<Value> default_value;
  std::string description;
  ReloadPolicy reload{ReloadPolicy::Live};
  std::function<std::vector<Diagnostic>(const Value&)> validate;
};
struct DocumentSchema {
  std::vector<SchemaField> fields;
  // Also validates dynamic collections, related values and unknown-field policy.
  std::function<std::vector<Diagnostic>(const DocumentSnapshot&)> validate_domain;
};
struct Edit {
  KeyPath key;
  std::optional<Value> baseline;
  // nullopt removes an override; absence differs from an explicit default.
  std::optional<Value> pending;
};
using EditBatch = std::vector<Edit>;
struct Conflict {
  KeyPath key;
  std::optional<Value> baseline;
  std::optional<Value> disk;
  std::optional<Value> pending;
};
enum class SaveStatus : std::uint8_t {
  Success,
  Conflict,
  Invalid,
  UnsupportedPatch,
  StorageFailure,
  DurabilityFailure,
  RevisionChanged,
};
struct SaveResult {
  SaveStatus status{SaveStatus::StorageFailure};
  // DurabilityFailure includes the snapshot that was already replaced on disk.
  std::optional<DocumentSnapshot> snapshot;
  std::vector<Conflict> conflicts;
  std::vector<Diagnostic> diagnostics;
};

// Rows are in desired order. An absent source inserts a row, omitted indices
// delete rows. A null field removes that assignment. Indices refer to baseline.
using TableFields = std::map<KeyPath, Value>;
// Guard a named table as one conflict unit while patching individual assignments.
// Removal deletes its explicit header and fields together.
struct NamedTableEdit {
  KeyPath key;
  TableFields baseline;
  bool remove{false};
};
using NamedTableEdits = std::vector<NamedTableEdit>;
[[nodiscard]] TableFields namedFields(const DocumentSnapshot& document, const KeyPath& key);
[[nodiscard]] SaveResult patchNamedTables(const DocumentSnapshot& current, const NamedTableEdits& tables,
                                          const EditBatch& edits, const DocumentSchema& schema = {});
[[nodiscard]] SaveResult saveNamedTables(const std::filesystem::path& path, const NamedTableEdits& tables,
                                         const EditBatch& edits, const DocumentSchema& schema = {});

struct TableRow {
  std::optional<std::size_t> source;
  std::map<KeyPath, std::optional<Value>> fields;
};
struct TableEdit {
  KeyPath key;
  DocumentSnapshot baseline;
  std::vector<TableRow> rows;
  // Explicit conflict resolution accepts only the reviewed collection.
  std::optional<DocumentSnapshot> reviewed;
};
[[nodiscard]] Result<std::vector<TableFields>> tableEntries(const DocumentSnapshot& document, const KeyPath& key);
[[nodiscard]] SaveResult patchTables(const DocumentSnapshot& current, const TableEdit& edit,
                                     const EditBatch& scalars = {}, const DocumentSchema& schema = {});
[[nodiscard]] SaveResult saveTables(const std::filesystem::path& path, const TableEdit& tables,
                                    const EditBatch& edits = {}, const DocumentSchema& schema = {});

struct StagedSaveResult {
  SaveResult result;
  // Exact pre-write bytes captured under the writer lock, including concurrent unrelated changes.
  // Populated on Success and DurabilityFailure; use for conditional rollback.
  std::optional<DocumentSnapshot> previous;
};

[[nodiscard]] Result<DocumentSnapshot> parseDocument(std::string_view bytes, const std::filesystem::path& path = {});
// Missing succeeds with exists=false; unreadable/invalid fails and never creates a file.
[[nodiscard]] Result<DocumentSnapshot> readDocument(const std::filesystem::path& path);
// Resolves existing symlinks even when their final file/directory is missing.
// Does not create anything; watchers can locate the target's existing parent.
[[nodiscard]] Result<std::filesystem::path> resolveDocumentTarget(const std::filesystem::path& path);
[[nodiscard]] std::vector<Diagnostic> validateDocument(const DocumentSnapshot& snapshot, const DocumentSchema& schema);
// Keep moves comments from replaced array elements above the new elements.
enum class ArrayComments : std::uint8_t { Replace, Keep };
[[nodiscard]] SaveResult patchDocument(const DocumentSnapshot& current, const EditBatch& edits,
                                       const DocumentSchema& schema = {});
[[nodiscard]] SaveResult patchDocument(const DocumentSnapshot& current, const EditBatch& edits,
                                       const DocumentSchema& schema, ArrayComments comments);
// Cooperating writers lock the canonical target's stable sibling .lock file.
// Arbitrary editors can still race between the final revision check and rename.
[[nodiscard]] SaveResult saveDocument(const std::filesystem::path& path, const EditBatch& edits,
                                      const DocumentSchema& schema = {});
[[nodiscard]] SaveResult saveDocument(const std::filesystem::path& path, const EditBatch& edits,
                                      const DocumentSchema& schema, ArrayComments comments);
[[nodiscard]] StagedSaveResult stageDocument(const std::filesystem::path& path, const EditBatch& edits,
                                             const DocumentSchema& schema = {});

// Conditional rollback for staged application: restores exact prior bytes/existence
// only while the staged revision and captured physical target are current.
// Pass stageDocument()/stageAppearanceDocument() previous; manually supplied
// snapshots must name the resolved destination in path. Uses the same writer lock.
[[nodiscard]] SaveResult restoreDocument(const std::filesystem::path& path, const DocumentRevision& staged,
                                         const DocumentSnapshot& previous, const DocumentSchema& schema = {});

}  // namespace HoloNight::Config
