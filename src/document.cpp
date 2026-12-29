#include "holonight/config/document.h"

#include "detail/source_index.h"
#include "holonight/config/appearance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <toml++/toml.hpp>

namespace HoloNight::Config {
using detail::contentStart;
using detail::SourceIndex;
namespace {
Diagnostic error(std::string message, const std::filesystem::path& path = {}) {
  return {
      .code = ErrorCode::ValidationError,
      .severity = Severity::Error,
      .message = std::move(message),
      .path = path.empty() ? std::nullopt : std::optional{path},
      .position = std::nullopt,
  };
}

std::string encode(const Value& value) {
  return std::visit(
      [](const auto& item) -> std::string {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, AggregateValue>) {
          return item.toml;
        } else {
          std::ostringstream output;
          output << toml::toml_formatter{toml::value<T>{item}};
          return output.str();
        }
      },
      value);
}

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
      {
        quote = character;
      }
    } else if (character == '=') {
      if (equal != std::string_view::npos) {
        return std::nullopt;
      }
      equal = i;
    } else if (character == '{' || character == '[' || character == ',' || character == '#') {
      {
        return std::nullopt;
      }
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
        path,
        DocumentEntry{.value = valueOf(node),
                      .source = span,
                      .assignment = table.is_inline() ? std::nullopt : assignment(snapshot.revision.bytes, span)});
    if (node.is_table()) {
      collect(*node.as_table(), path, snapshot, index);
    }
  }
}

bool equivalent(const Value& left, const Value& right) {
  const auto* a = std::get_if<double>(&left);
  const auto* b = std::get_if<double>(&right);
  return left == right || (a != nullptr && b != nullptr && std::isnan(*a) && std::isnan(*b));
}

const Value* findValue(const DocumentSnapshot& doc, const KeyPath& key) {
  const auto it = doc.overrides.find(key);
  return it == doc.overrides.end() ? nullptr : &it->second.value;
}

const Value* pointer(const std::optional<Value>& value) { return value ? &*value : nullptr; }

bool equivalent(const Value* left, const Value* right) {
  return left == right || (left != nullptr && right != nullptr && equivalent(*left, *right));
}

bool sameFields(const TableFields& left, const TableFields& right) {
  return std::ranges::equal(
      left, right, [](const auto& a, const auto& b) { return a.first == b.first && equivalent(a.second, b.second); });
}

bool hasErrors(const std::vector<Diagnostic>& diagnostics) {
  return std::ranges::any_of(diagnostics, [](const Diagnostic& item) { return item.severity == Severity::Error; });
}

std::string keyText(const KeyPath& path) {
  std::string result;
  for (const auto& key : path) {
    if (!result.empty()) {
      result += '.';
    }
    result += encode(Value{key});
  }
  return result;
}

// Retain actual TOML comments inside a removed multiline array. A '#' inside
// any basic/literal (including multiline) string is part of the value instead.
std::string retainedComments(std::string_view value) {
  std::string result;
  char quote = 0;
  bool multiline = false;
  for (std::size_t i = 0; i < value.size();) {
    const char character = value[i];
    if (quote != 0) {
      if (quote == '"' && character == '\\') {
        i += std::min<std::size_t>(2, value.size() - i);
      } else if (character == quote && (!multiline || value.substr(i, 3) == std::string(3, quote))) {
        i += multiline ? 3 : 1;
        quote = 0;
      } else {
        {
          ++i;
        }
      }
    } else if (character == '\'' || character == '"') {
      quote = character;
      multiline = value.substr(i, 3) == std::string(3, quote);
      i += multiline ? 3 : 1;
    } else if (character == '#') {
      const auto end = value.find('\n', i);
      const auto next = end == std::string_view::npos ? value.size() : end + 1;
      result += value.substr(i, next - i);
      i = next;
    } else {
      {
        ++i;
      }
    }
  }
  return result;
}

struct Replacement {
  SourceSpan span;
  std::string text;
};
}  // namespace

std::optional<Value> DocumentSnapshot::value(const KeyPath& key) const {
  const auto found = overrides.find(key);
  return found == overrides.end() ? std::nullopt : std::optional{found->second.value};
}

Result<DocumentSnapshot> parseDocument(std::string_view bytes, const std::filesystem::path& path) {
  if (bytes.size() > kMaximumDocumentBytes) {
    auto diagnostic = error("document exceeds 65536 bytes", path);
    diagnostic.code = ErrorCode::TooLarge;
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
  try {
    const auto table = toml::parse(bytes, path.string());
    DocumentSnapshot result{.path = path, .revision = {.exists = true, .bytes = std::string{bytes}}, .overrides = {}};
    collect(table, {}, result, SourceIndex{bytes});
    return Result<DocumentSnapshot>::success(std::move(result));
  } catch (const toml::parse_error& failure) {
    auto diagnostic = error(std::string{failure.description()}, path);
    diagnostic.code = ErrorCode::SyntaxError;
    diagnostic.position = SourcePosition{.line = failure.source().begin.line, .column = failure.source().begin.column};
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
}

Result<DocumentSnapshot> readDocument(const std::filesystem::path& path) {
  std::error_code failure;
  const auto status = std::filesystem::status(path, failure);
  if (status.type() == std::filesystem::file_type::not_found &&
      (!failure || failure == std::errc::no_such_file_or_directory)) {
    // Dangling symlinks are storage errors, not missing configuration files.
    std::error_code link_error;
    if (!std::filesystem::is_symlink(std::filesystem::symlink_status(path, link_error))) {
      DocumentSnapshot missing;
      missing.path = path;
      return Result<DocumentSnapshot>::success(std::move(missing));
    }
  }
  if (failure || !std::filesystem::is_regular_file(status)) {
    auto diagnostic = error("configuration is not a readable regular file", path);
    diagnostic.code = ErrorCode::IoError;
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    auto diagnostic = error("cannot open configuration file", path);
    diagnostic.code = ErrorCode::IoError;
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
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
    return Result<DocumentSnapshot>::failure({std::move(diagnostic)});
  }
  return parseDocument(bytes, path);
}

std::vector<Diagnostic> validateDocument(const DocumentSnapshot& snapshot, const DocumentSchema& schema) {
  std::vector<Diagnostic> diagnostics;
  for (const auto& field : schema.fields) {
    const auto* value = findValue(snapshot, field.key);
    if (!value) {
      value = pointer(field.default_value);
    }
    if (!value) {
      continue;
    }
    if (field.default_value && value->index() != field.default_value->index() &&
        !(std::holds_alternative<double>(*field.default_value) && std::holds_alternative<std::int64_t>(*value))) {
      diagnostics.push_back(error("invalid type for " + keyText(field.key), snapshot.path));
    } else if (field.validate) {
      auto errors = field.validate(*value);
      diagnostics.insert(diagnostics.end(), errors.begin(), errors.end());
    }
  }
  if (schema.validate_domain) {
    auto errors = schema.validate_domain(snapshot);
    diagnostics.insert(diagnostics.end(), errors.begin(), errors.end());
  }
  return diagnostics;
}

namespace {
Result<EditBatch> normalizeEdits(const EditBatch& edits, const std::filesystem::path& path) {
  EditBatch batch = edits;
  for (auto& edit : batch) {
    if (!edit.pending) {
      continue;
    }
    const auto literal = "value = " + encode(*edit.pending);
    if (literal.size() <= kMaximumDocumentBytes) {
      try {
        const auto root = toml::parse(literal);
        const auto* node = root.get("value");
        if (root.size() == 1 && node != nullptr) {
          edit.pending = valueOf(*node);
          continue;
        }
      } catch (const toml::parse_error&) {
        // Reject malformed literals just like extra assignments or headers.
      }
    }
    return Result<EditBatch>::failure({error("invalid value literal", path)});
  }
  return Result<EditBatch>::success(std::move(batch));
}

bool planEdit(const DocumentSnapshot& current, const Edit& edit, std::vector<Replacement>& replacements,
              std::map<KeyPath, std::string>& insertions, SaveResult& result, ArrayComments comments,
              const std::string& line_break) {
  const auto* disk = findValue(current, edit.key);
  if (equivalent(disk, pointer(edit.pending))) {
    return true;
  }
  if (!equivalent(disk, pointer(edit.baseline))) {
    result.conflicts.push_back(
        {.key = edit.key, .baseline = edit.baseline, .disk = current.value(edit.key), .pending = edit.pending});
    return true;
  }
  const auto entry = current.overrides.find(edit.key);
  if (entry == current.overrides.end()) {
    if (edit.pending) {
      KeyPath parent(edit.key.begin(), edit.key.end() - 1);
      insertions[parent] += keyText({edit.key.back()}) + " = " + encode(*edit.pending) + line_break;
    }
    return true;
  }
  const auto& selected = entry->second;
  // AoT spans cover several assignments; never replace them as a scalar literal.
  if (!selected.assignment) {
    result.diagnostics.push_back(error("value has no safely editable assignment: " + keyText(edit.key), current.path));
    return false;
  }
  const auto original_value = std::string_view{current.revision.bytes}.substr(
      selected.source.begin, selected.source.end - selected.source.begin);
  auto text = edit.pending ? encode(*edit.pending) : retainedComments(original_value);
  if (comments == ArrayComments::Keep && edit.pending && original_value.starts_with('[') && text.starts_with('[')) {
    const auto retained = retainedComments(original_value);
    if (!retained.empty()) {
      const auto* newline = original_value.find("\r\n") == std::string_view::npos ? "\n" : "\r\n";
      text.insert(1, newline + retained);
    }
  }
  replacements.push_back({
      .span = edit.pending ? selected.source : *selected.assignment,
      .text = std::move(text),
  });
  return true;
}

bool planEdits(const DocumentSnapshot& current, const EditBatch& batch, std::vector<Replacement>& replacements,
               std::map<KeyPath, std::string>& insertions, SaveResult& result, ArrayComments comments) {
  const std::string line_break = current.revision.bytes.find("\r\n") == std::string::npos ? "\n" : "\r\n";
  std::set<KeyPath> keys;
  for (const auto& edit : batch) {
    if (edit.key.empty() || !keys.insert(edit.key).second) {
      result.diagnostics.push_back(error("empty or duplicate edit key", current.path));
      return false;
    }
    if (!planEdit(current, edit, replacements, insertions, result, comments, line_break)) {
      return false;
    }
  }
  return true;
}

std::optional<KeyPath> headerPath(std::string_view statement) {
  const auto first = statement.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos || statement[first] != '[' || statement.substr(first, 2) == "[[") {
    return {};
  }
  // Let toml++ decode header paths, including quoted keys containing dots.
  const auto probe = parseDocument(std::string{statement} + "\n\"__hn_probe\" = 0\n");
  if (!probe || probe.value->overrides.size() != 1) {
    return {};
  }
  auto path = probe.value->overrides.begin()->first;
  path.pop_back();
  return path;
}

std::map<KeyPath, std::size_t> insertionPoints(const DocumentSnapshot& current) {
  const std::string_view bytes = current.revision.bytes;
  std::map<KeyPath, std::size_t> points;
  std::vector<SourceSpan> spans;
  for (const auto& [key, entry] : current.overrides) {
    const auto span = entry.source;
    if (bytes.substr(span.begin, span.end - span.begin).find('\n') != std::string_view::npos) spans.push_back(span);
  }
  std::ranges::sort(spans, {}, &SourceSpan::begin);
  auto span = spans.begin();
  std::size_t covered = 0;
  for (auto line = contentStart(bytes); line < bytes.size();) {
    while (span != spans.end() && span->begin < line) {
      covered = std::max(covered, span->end);
      ++span;
    }
    const auto end = bytes.find('\n', line);
    const auto next = end == std::string_view::npos ? bytes.size() : end + 1;
    if (line >= covered) {
      if (auto path = headerPath(bytes.substr(line, next - line))) points.emplace(std::move(*path), next);
    }
    line = next;
  }
  return points;
}

void planInsertions(const DocumentSnapshot& current, const std::map<KeyPath, std::string>& insertions,
                    std::vector<Replacement>& replacements) {
  if (insertions.empty()) return;
  const auto& original = current.revision.bytes;
  const std::string newline = original.find("\r\n") == std::string::npos ? "\n" : "\r\n";
  std::map<KeyPath, std::size_t> points;
  if (!insertions.rbegin()->first.empty()) points = insertionPoints(current);
  points[{}] = contentStart(original);
  std::map<std::size_t, std::string> groups;
  for (const auto& [parent, text] : insertions) {
    const auto found = points.find(parent);
    const auto pos = found == points.end() ? original.size() : found->second;
    auto& group = groups[pos];
    if (pos != contentStart(original) && original[pos - 1] != '\n') group += newline;
    if (found == points.end()) group += '[' + keyText(parent) + ']' + newline;
    group += text;
  }
  for (auto& [pos, text] : groups) replacements.push_back({{pos, pos}, std::move(text)});
}

Result<DocumentSnapshot> applyReplacements(const DocumentSnapshot& current, std::vector<Replacement>& replacements,
                                           const EditBatch& batch) {
  std::ranges::sort(replacements, [](const auto& left, const auto& right) {
    if (left.span.begin != right.span.begin) {
      return left.span.begin < right.span.begin;
    }
    return left.span.end < right.span.end;
  });
  const auto& bytes = current.revision.bytes;
  std::string candidate;
  candidate.reserve(bytes.size());
  std::size_t cursor = 0;
  for (const auto& [span, text] : replacements) {
    if (span.begin < cursor || span.end > bytes.size() || span.begin > span.end) {
      return Result<DocumentSnapshot>::failure({error("overlapping patches", current.path)});
    }
    candidate.append(bytes, cursor, span.begin - cursor);
    candidate += text;
    cursor = span.end;
  }
  candidate.append(bytes, cursor);
  auto parsed = parseDocument(candidate, current.path);
  if (!parsed) {
    return parsed;
  }
  for (const auto& edit : batch) {
    if (!equivalent(findValue(*parsed.value, edit.key), pointer(edit.pending))) {
      return Result<DocumentSnapshot>::failure({error("candidate does not match requested value", current.path)});
    }
  }
  return parsed;
}
}  // namespace

SaveResult patchDocument(const DocumentSnapshot& current, const EditBatch& edits, const DocumentSchema& schema) {
  return patchDocument(current, edits, schema, ArrayComments::Replace);
}

SaveResult patchDocument(const DocumentSnapshot& current, const EditBatch& edits, const DocumentSchema& schema,
                         ArrayComments comments) {
  SaveResult result;
  result.diagnostics = validateDocument(current, schema);
  if (hasErrors(result.diagnostics)) {
    result.status = SaveStatus::Invalid;
    return result;
  }
  auto batch = normalizeEdits(edits, current.path);
  if (!batch) {
    result.status = SaveStatus::UnsupportedPatch;
    result.diagnostics = std::move(batch.diagnostics);
    return result;
  }
  std::vector<Replacement> replacements;
  replacements.reserve(edits.size());
  std::map<KeyPath, std::string> insertions;
  if (!planEdits(current, *batch.value, replacements, insertions, result, comments)) {
    result.status = SaveStatus::UnsupportedPatch;
    return result;
  }
  if (!result.conflicts.empty()) {
    result.status = SaveStatus::Conflict;
    return result;
  }
  planInsertions(current, insertions, replacements);
  auto parsed = applyReplacements(current, replacements, *batch.value);
  if (!parsed) {
    result.status = SaveStatus::UnsupportedPatch;
    result.diagnostics = std::move(parsed.diagnostics);
    return result;
  }
  result.diagnostics = validateDocument(*parsed.value, schema);
  if (hasErrors(result.diagnostics)) {
    result.status = SaveStatus::Invalid;
    return result;
  }
  result.status = SaveStatus::Success;
  result.snapshot = std::move(parsed.value);
  return result;
}
namespace {
using Entries = std::vector<TableFields>;

const toml::node* lookup(const toml::table& root, const KeyPath& path) {
  const toml::node* node = &root;
  for (const auto& key : path) {
    if ((node == nullptr) || !node->is_table()) {
      return nullptr;
    }
    node = node->as_table()->get(key);
  }
  return node;
}

void fieldsOf(const toml::table& table, KeyPath prefix, TableFields& fields) {
  for (const auto& [key, node] : table) {
    prefix.emplace_back(key.str());
    if (node.is_table() && !node.as_table()->is_inline()) {
      fieldsOf(*node.as_table(), prefix, fields);
    } else {
      fields.emplace(prefix, valueOf(node));
    }
    prefix.pop_back();
  }
}

std::string spelling(const KeyPath& key) {
  std::string text;
  for (const auto& part : key) {
    if (!text.empty()) {
      text += '.';
    }
    text +=
        !part.empty() && part.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                             std::string::npos
            ? part
            : encode(part);
  }
  return text;
}

std::size_t lineEnd(const std::string& bytes, std::size_t pos) {
  auto end = bytes.find('\n', pos);
  return end == std::string::npos ? bytes.size() : end + 1;
}

// A table's source ends at its header. Walk actual values so header-like
// lines inside multiline strings and arrays cannot split an entry.
std::size_t blockEnd(const SourceIndex& index, const std::string& bytes, const toml::table& table) {
  auto end = lineEnd(bytes, index.offset(table.source().end));
  for (const auto& [key, node] : table) {
    if (node.is_table() && !node.as_table()->is_inline()) {
      end = std::max(end, blockEnd(index, bytes, *node.as_table()));
    } else if (node.is_array_of_tables() && !node.as_array()->empty() &&
               !node.as_array()->front().as_table()->is_inline()) {
      for (const auto& child : *node.as_array()) {
        end = std::max(end, blockEnd(index, bytes, *child.as_table()));
      }
    } else {
      end = std::max(end, lineEnd(bytes, index.offset(node.source().end)));
    }
  }
  return end;
}

std::size_t leadingComments(const std::string& bytes, std::size_t start) {
  const auto line = bytes.rfind('\n', start);
  start = line == std::string::npos ? contentStart(bytes) : line + 1;
  while (start > contentStart(bytes) + 1) {
    const auto prev = bytes.rfind('\n', start - 2);
    const auto begin = prev == std::string::npos ? contentStart(bytes) : prev + 1;
    const auto first = bytes.find_first_not_of(" \t", begin);
    if (first >= start || bytes[first] != '#') {
      break;
    }
    start = begin;
  }
  return start;
}

struct Layout {
  bool literal = false;
  SourceSpan span{};
  std::vector<SourceSpan> rows;
};

std::optional<Layout> layout(const SourceIndex& index, const DocumentSnapshot& doc, const KeyPath& key,
                             const toml::table& root) {
  const auto& bytes = doc.revision.bytes;
  Layout result;
  const auto* node = lookup(root, key);
  if (node == nullptr) {
    result.span = {.begin = bytes.size(), .end = bytes.size()};
    return result;
  }
  if (!node->is_array()) {
    return {};
  }
  result.span = doc.overrides.at(key).source;
  result.literal = bytes.at(result.span.begin) == '[' && bytes.compare(result.span.begin, 2, "[[") != 0;
  for (const auto& item : *node->as_array()) {
    if (!item.is_table() || item.as_table()->is_inline() != result.literal) {
      return {};
    }
    auto begin = index.offset(item.source().begin);
    auto end = index.offset(item.source().end);
    if (!result.literal) {
      begin = leadingComments(bytes, begin);
      end = blockEnd(index, bytes, *item.as_table());
      if (!result.rows.empty() && bytes.find_first_not_of(" \t\r\n", result.rows.back().end) < begin) {
        return {};
      }
    }
    result.rows.push_back({.begin = begin, .end = end});
  }
  if (!result.literal && !result.rows.empty()) {
    result.span = {.begin = result.rows.front().begin, .end = result.rows.back().end};
  }
  return result;
}

std::optional<std::string> newRow(const TableRow& row, const KeyPath& key, bool literal, const std::string& newline) {
  std::string text = literal ? "{ " : "[[" + spelling(key) + "]]" + newline;
  bool first = true;
  for (const auto& [field, value] : row.fields) {
    if (!value || field.empty()) {
      return {};
    }
    if (literal && !first) {
      text += ", ";
    }
    text += spelling(field) + " = " + encode(*value);
    if (!literal) {
      text += newline;
    }
    first = false;
  }
  return literal ? text + " }" : text;
}

std::optional<SourceSpan> fieldSpan(const SourceIndex& index, const std::string& bytes, const toml::table& table,
                                    const KeyPath& field, const toml::node& node, bool remove) {
  auto begin = index.offset(node.source().begin);
  auto end = index.offset(node.source().end);
  if (remove) {
    if (table.is_inline()) {
      if (field.size() != 1) {
        return {};
      }
      begin = index.offset(table.find(field.front())->first.source().begin);
      auto next = bytes.find_first_not_of(" \t", end);
      auto prev = bytes.find_last_not_of(" \t", begin - 1);
      if (next < bytes.size() && bytes[next] == ',') {
        end = next + 1;
      } else if (prev != std::string::npos && bytes[prev] == ',') {
        begin = prev;
      }
    } else {
      auto assignmentSpan = assignment(bytes, {.begin = begin, .end = end});
      if (!assignmentSpan) {
        return {};
      }
      begin = assignmentSpan->begin;
      if (bytes.find_first_not_of(" \t\r", end) == lineEnd(bytes, end) - 1) {
        end = lineEnd(bytes, end);
      }
    }
  }
  return SourceSpan{.begin = begin, .end = end};
}
void addFields(const SourceIndex& index, std::vector<Replacement>& changes, std::string extra, const toml::table& table,
               SourceSpan span, const std::string& bytes, const std::string& newline) {
  const auto literal = table.is_inline();
  if (!extra.empty()) {
    auto pos = literal ? span.end - 1 : lineEnd(bytes, index.offset(table.source().end));
    if (!literal && (pos != 0U) && bytes[pos - 1] != '\n') {
      extra.insert(0, newline);
    }
    changes.push_back({.span = {.begin = pos, .end = pos}, .text = extra});
  }
}
void appendField(std::string& extra, const KeyPath& field, const Value& value, bool literal, std::size_t count,
                 const std::string& newline) {
  if (literal && (count != 0 || !extra.empty())) {
    extra += ", ";
  }
  extra += spelling(field) + " = " + encode(value);
  if (!literal) {
    extra += newline;
  }
}
std::optional<std::string> renderRow(const SourceIndex& index, const DocumentSnapshot& doc, const Layout& source,
                                     const toml::table& root, const TableRow& row, const KeyPath& key,
                                     const std::string& newline) {
  const auto& bytes = doc.revision.bytes;
  const auto literal = source.literal;
  if (!row.source) {
    return newRow(row, key, literal, newline);
  }
  const auto span = source.rows.at(*row.source);
  auto text = bytes.substr(span.begin, span.end - span.begin);
  const auto& table = *lookup(root, key)->as_array()->at(*row.source).as_table();
  std::vector<Replacement> changes;
  std::string extra;
  const auto count = table.size();
  for (const auto& [field, value] : row.fields) {
    if (field.empty()) {
      return {};
    }
    const auto* node = lookup(table, field);
    if (node == nullptr) {
      if (value) {
        appendField(extra, field, *value, literal, count, newline);
      }
      continue;
    }
    if (node->is_table() && !node->as_table()->is_inline()) {
      return {};
    }
    const auto range = fieldSpan(index, bytes, table, field, *node, !value);
    if (!range) {
      return {};
    }
    changes.push_back({.span = *range, .text = value ? encode(*value) : std::string{}});
  }
  addFields(index, changes, extra, table, span, bytes, newline);
  std::ranges::sort(changes, [](const auto& left, const auto& right) { return left.span.begin > right.span.begin; });
  auto limit = span.end;
  for (const auto& change : changes) {
    if (change.span.begin < span.begin || change.span.end > limit) {
      return {};
    }
    text.replace(change.span.begin - span.begin, change.span.end - change.span.begin, change.text);
    limit = change.span.begin;
  }
  return text;
}

// In multiline inline arrays, comments on a value's line belong to that
// value. Full comment lines before the next table travel with that table.
struct InlineTrivia {
  std::string before;
  std::string before_comma;
  std::string after;
};

std::string inlineRows(const std::string& bytes, const Layout& source, const std::vector<std::string>& rows,
                       const TableEdit& edit) {
  std::vector<InlineTrivia> trivia;
  auto cursor = source.span.begin + 1;
  bool trailing = false;
  for (const auto span : source.rows) {
    auto& item = trivia.emplace_back();
    item.before = bytes.substr(cursor, span.begin - cursor);
    cursor = span.end;
    auto next = bytes.find_first_not_of(" \t", cursor);
    trailing = next < source.span.end && bytes[next] == ',';
    if (trailing) {
      item.before_comma = bytes.substr(cursor, next - cursor);
      cursor = next + 1;
      next = bytes.find_first_not_of(" \t", cursor);
    }
    if (next < source.span.end && bytes[next] == '#') {
      const auto end = lineEnd(bytes, next);
      item.after += bytes.substr(cursor, end - cursor);
      cursor = end;
    }
  }
  std::string output = "[";
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const auto original = edit.rows[index].source;
    if (original) {
      output += trivia[*original].before;
    } else if (index != 0) {
      output += ' ';
    }
    output += rows[index];
    if (original) {
      output += trivia[*original].before_comma;
    }
    if (index + 1 < rows.size() || trailing) {
      output += ',';
    }
    if (original) {
      output += trivia[*original].after;
    }
  }
  return output + bytes.substr(cursor, source.span.end - cursor);
}

std::string joinRows(const std::string& bytes, const Layout& source, const std::vector<std::string>& rows,
                     const std::string& newline, const TableEdit& edit) {
  std::string output;
  if (!source.literal) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if ((i != 0U) && !output.ends_with('\n')) {
        output += newline;
      }
      if ((i != 0U) && i < source.rows.size()) {
        output += bytes.substr(source.rows[i - 1].end, source.rows[i].begin - source.rows[i - 1].end);
      }
      output += rows[i];
    }
    return output;
  }
  return inlineRows(bytes, source, rows, edit);
}
std::optional<std::string> render(const DocumentSnapshot& doc, const TableEdit& edit, const Entries& original,
                                  Entries& expected) {
  const auto& bytes = doc.revision.bytes;
  const auto root = toml::parse(bytes);
  const SourceIndex index(bytes);
  const auto source = layout(index, doc, edit.key, root);
  if (!source) {
    return {};
  }
  const std::string newline = bytes.find("\r\n") == std::string::npos ? "\n" : "\r\n";
  std::vector<bool> used(original.size());
  std::vector<std::string> rows;
  for (const auto& row : edit.rows) {
    TableFields fields;
    if (row.source) {
      if (*row.source >= original.size() || used[*row.source]) {
        return {};
      }
      used[*row.source] = true;
      fields = original[*row.source];
    }
    for (const auto& [field, value] : row.fields) {
      if (value) {
        fields[field] = *value;
      } else {
        fields.erase(field);
      }
    }
    expected.push_back(std::move(fields));
    auto text = renderRow(index, doc, *source, root, row, edit.key, newline);
    if (!text) {
      return {};
    }
    rows.push_back(std::move(*text));
  }
  return joinRows(bytes, *source, rows, newline, edit);
}
}  // namespace

Result<Entries> tableEntries(const DocumentSnapshot& document, const KeyPath& key) {
  try {
    auto root = toml::parse(document.revision.bytes);
    const auto* node = lookup(root, key);
    Entries entries;
    if ((node == nullptr) && !key.empty()) {
      return Result<Entries>::success({});
    }
    if ((node != nullptr) && node->is_array()) {
      for (const auto& row : *node->as_array()) {
        if (!row.is_table()) {
          return Result<Entries>::failure({error("expected table entry", document.path)});
        }
        fieldsOf(*row.as_table(), {}, entries.emplace_back());
      }
      return Result<Entries>::success(std::move(entries));
    }
  } catch (const toml::parse_error&) {
  }
  return Result<Entries>::failure({error("expected array of tables", document.path)});
}

namespace {
std::optional<std::string> replaceTables(const DocumentSnapshot& target, const KeyPath& key, const Layout& dest,
                                         std::string replacement) {
  auto bytes = target.revision.bytes;

  const bool literal = replacement.starts_with('[') && !replacement.starts_with("[[") && !replacement.empty() &&
                       replacement.back() == ']';
  if (literal != dest.literal) {
    if (literal) {
      bytes.erase(dest.span.begin, dest.span.end - dest.span.begin);
      bytes.insert(contentStart(bytes),
                   spelling(key) + " = " + replacement + (bytes.find("\r\n") == std::string::npos ? "\n" : "\r\n"));
    } else {
      const auto& entry = target.overrides.at(key);
      if (!entry.assignment) {
        return std::nullopt;
      }
      bytes.erase(entry.assignment->begin, entry.assignment->end - entry.assignment->begin);
      if (bytes.size() > contentStart(bytes) && bytes.back() != '\n') {
        bytes += '\n';
      }
      bytes += replacement;
    }
    return bytes;
  }
  if (!dest.literal && !replacement.empty()) {
    const std::string newline = bytes.find("\r\n") == std::string::npos ? "\n" : "\r\n";
    if (dest.span.begin != contentStart(bytes) && bytes[dest.span.begin - 1] != '\n') {
      replacement.insert(0, newline);
    }
    if (dest.span.end < bytes.size() && replacement.back() != '\n') {
      replacement += newline;
    }
  }
  bytes.replace(dest.span.begin, dest.span.end - dest.span.begin, replacement);
  return bytes;
}
std::optional<DocumentSnapshot> applyTables(const DocumentSnapshot& target, const KeyPath& key, const std::string& text,
                                            const Entries& expected) {
  auto root = toml::parse(target.revision.bytes);
  const SourceIndex index(target.revision.bytes);
  auto dest = layout(index, target, key, root);
  if (!dest) {
    return {};
  }
  auto bytes = replaceTables(target, key, *dest, text);
  if (!bytes) {
    return {};
  }
  auto parsed = parseDocument(*bytes, target.path);
  if (!parsed) {
    return {};
  }
  auto actual = tableEntries(*parsed.value, key);
  if (!actual || !std::ranges::equal(*actual.value, expected, sameFields)) {
    return {};
  }
  auto after = toml::parse(*bytes);
  auto erase = [&](toml::table& tree) {
    auto* parent = &tree;
    for (auto i = key.begin(); i != key.end() - 1; ++i) {
      parent = (*parent)[*i].as_table();
      if (parent == nullptr) {
        return;
      }
    }
    parent->erase(key.back());
  };
  erase(root);
  erase(after);
  // A new segmented array header may introduce implicit parent tables.
  for (auto depth = key.size() - 1; depth > 0; --depth) {
    KeyPath prefix(key.begin(), key.begin() + static_cast<std::ptrdiff_t>(depth));
    const auto* parent = lookup(after, prefix);
    if (lookup(root, prefix) != nullptr || parent == nullptr || !parent->is_table() || !parent->as_table()->empty()) {
      break;
    }
    toml::table* ancestor = &after;
    for (auto segment = prefix.begin(); segment != prefix.end() - 1; ++segment) {
      ancestor = (*ancestor)[*segment].as_table();
    }
    ancestor->erase(prefix.back());
  }
  if (root != after) {
    return {};
  }
  return std::move(parsed.value);
}
}  // namespace
TableFields namedFields(const DocumentSnapshot& document, const KeyPath& key) {
  TableFields fields;
  for (auto it = document.overrides.lower_bound(key); it != document.overrides.end(); ++it) {
    const auto& [path, entry] = *it;
    if (path.size() < key.size() || !std::equal(key.begin(), key.end(), path.begin())) break;
    if (path.size() > key.size()) {
      fields.emplace(path, entry.value);
    }
  }
  return fields;
}

SaveResult patchNamedTables(const DocumentSnapshot& current, const NamedTableEdits& tables, const EditBatch& edits,
                            const DocumentSchema& schema) {
  EditBatch batch = edits;
  SaveResult result;
  for (const auto& table : tables) {
    if (!sameFields(namedFields(current, table.key), table.baseline)) {
      result.status = SaveStatus::Conflict;
      result.conflicts.push_back({.key = table.key, .baseline = {}, .disk = {}, .pending = {}});
    } else if (table.remove) {
      for (const auto& [key, value] : table.baseline) {
        batch.push_back({.key = key, .baseline = value, .pending = {}});
      }
    }
  }
  if (!result.conflicts.empty()) return result;
  result = patchDocument(current, batch, {}, ArrayComments::Keep);
  if (!result.snapshot) return result;
  for (const auto& table : tables) {
    if (!table.remove) continue;
    auto bytes = result.snapshot->revision.bytes;
    const auto root = toml::parse(bytes);
    const auto* node = lookup(root, table.key);
    if (!node) continue;  // Dotted assignments without an explicit header.
    if (!table.key.empty() && node->is_table() && node->as_table()->empty() && !node->as_table()->is_inline()) {
      const SourceIndex index(bytes);
      const auto begin = index.offset(node->source().begin);
      const auto end = index.offset(node->source().end);
      if (headerPath(std::string_view(bytes).substr(begin, end - begin)) == table.key) {
        bytes.erase(begin, end - begin);
        auto parsed = parseDocument(bytes, current.path);
        if (parsed && !lookup(toml::parse(bytes), table.key)) {
          result.snapshot = std::move(parsed.value);
          continue;
        }
      }
    }
    result.status = SaveStatus::UnsupportedPatch;
    result.snapshot.reset();
    result.diagnostics = {error("cannot safely remove named table", current.path)};
    return result;
  }
  result.diagnostics = validateDocument(*result.snapshot, schema);
  if (hasErrors(result.diagnostics)) {
    result.status = SaveStatus::Invalid;
    result.snapshot.reset();
  }
  return result;
}

SaveResult patchTables(const DocumentSnapshot& current, const TableEdit& edit, const EditBatch& scalars,
                       const DocumentSchema& schema) {
  SaveResult result;
  const auto unsupported = [&] {
    result.status = SaveStatus::UnsupportedPatch;
    result.diagnostics = {error("cannot preserve array of tables: " + spelling(edit.key), current.path)};
    return result;
  };
  result.diagnostics = validateDocument(current, schema);
  if (hasErrors(result.diagnostics)) {
    result.status = SaveStatus::Invalid;
    return result;
  }
  const auto& key = edit.key;
  if (key.empty() || std::ranges::any_of(scalars, [&](const Edit& item) { return item.key == key; })) {
    return unsupported();
  }
  auto original = tableEntries(edit.baseline, key);
  if (!original) {
    return unsupported();
  }
  const auto* disk = findValue(current, key);
  const auto* baseline = findValue(edit.baseline, key);
  const auto& reviewed = edit.reviewed ? *edit.reviewed : edit.baseline;
  // Reuse the latest formatting on a semantic match. After conflict review
  // the pending rows still refer to the original document, never disk indices.
  const auto& source = equivalent(disk, baseline) ? current : edit.baseline;
  Entries expected;
  auto text = render(source, edit, *original.value, expected);
  if (!text) {
    return unsupported();
  }
  const auto apply = [&](const DocumentSnapshot& target) { return applyTables(target, key, *text, expected); };
  auto pending = apply(source);
  if (!pending) {
    return unsupported();
  }
  const auto* desired = findValue(*pending, key);
  if (!equivalent(disk, desired) && !equivalent(disk, findValue(reviewed, key))) {
    result.status = SaveStatus::Conflict;
    result.conflicts.push_back(
        {.key = key, .baseline = reviewed.value(key), .disk = current.value(key), .pending = pending->value(key)});
    return result;
  }
  auto patched = patchDocument(current, scalars);
  if (!patched.snapshot) {
    return patched;
  }
  if (!equivalent(disk, desired)) {
    if (patched.snapshot->revision != source.revision) {
      pending = apply(*patched.snapshot);
    }
    if (!pending) {
      return unsupported();
    }
    patched.snapshot = std::move(pending);
  }
  result.diagnostics = validateDocument(*patched.snapshot, schema);
  if (hasErrors(result.diagnostics)) {
    result.status = SaveStatus::Invalid;
    return result;
  }
  patched.diagnostics = std::move(result.diagnostics);
  return patched;
}
}  // namespace HoloNight::Config
