#include "detail/document_internal.h"
#include "detail/source_index.h"

#include <algorithm>

namespace HoloNight::Config {
using detail::assignment;
using detail::contentStart;
using detail::encode;
using detail::equivalent;
using detail::error;
using detail::findValue;
using detail::hasErrors;
using detail::headerPath;
using detail::Replacement;
using detail::sameFields;
using detail::SourceIndex;
using detail::valueOf;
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
  result.rows.reserve(node->as_array()->size());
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
  trivia.reserve(source.rows.size());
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
struct TableSource {
  TableSource(const DocumentSnapshot& snapshot, toml::table tree)
      : document(snapshot), root(std::move(tree)), index(snapshot.revision.bytes) {}
  std::reference_wrapper<const DocumentSnapshot> document;
  toml::table root;
  SourceIndex index;
};

std::optional<std::string> render(const TableSource& input, const TableEdit& edit, const Entries& original,
                                  Entries& expected) {
  const auto& [snapshot, root, index] = input;
  const auto& doc = snapshot.get();
  const auto& bytes = doc.revision.bytes;
  const auto source = layout(index, doc, edit.key, root);
  if (!source) {
    return {};
  }
  const std::string newline = bytes.find("\r\n") == std::string::npos ? "\n" : "\r\n";
  std::vector<bool> used(original.size());
  std::vector<std::string> rows;
  rows.reserve(edit.rows.size());
  expected.reserve(edit.rows.size());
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
Result<Entries> entriesOf(const toml::table& root, const DocumentSnapshot& document, const KeyPath& key) {
  const auto* node = lookup(root, key);
  Entries entries;
  if ((node == nullptr) && !key.empty()) {
    return Result<Entries>::success({});
  }
  if ((node != nullptr) && node->is_array()) {
    entries.reserve(node->as_array()->size());
    for (const auto& row : *node->as_array()) {
      if (!row.is_table()) {
        return Result<Entries>::failure({error("expected table entry", document.path)});
      }
      fieldsOf(*row.as_table(), {}, entries.emplace_back());
    }
    return Result<Entries>::success(std::move(entries));
  }
  return Result<Entries>::failure({error("expected array of tables", document.path)});
}
}  // namespace

Result<Entries> tableEntries(const DocumentSnapshot& document, const KeyPath& key) {
  try {
    return entriesOf(toml::parse(document.revision.bytes), document, key);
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
std::optional<DocumentSnapshot> applyTables(TableSource& input, const KeyPath& key, const std::string& text,
                                            const Entries& expected) {
  auto& [snapshot, root, index] = input;
  const auto& target = snapshot.get();
  auto dest = layout(index, target, key, root);
  if (!dest) {
    return {};
  }
  auto bytes = replaceTables(target, key, *dest, text);
  if (!bytes) {
    return {};
  }
  toml::table after;
  auto parsed = detail::parseSnapshot(*bytes, target.path, after);
  if (!parsed) {
    return {};
  }
  auto actual = entriesOf(after, *parsed.value, key);
  if (!actual || !std::ranges::equal(*actual.value, expected, sameFields)) {
    return {};
  }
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
    if (path.size() < key.size() || !std::equal(key.begin(), key.end(), path.begin())) {
      break;
    }
    if (path.size() > key.size()) {
      fields.emplace(path, entry.value);
    }
  }
  return fields;
}

namespace {
bool removeHeaders(DocumentSnapshot& snapshot, const NamedTableEdits& tables, toml::table& removal_root) {
  for (const auto& table : tables) {
    if (!table.remove) {
      continue;
    }
    const auto* node = lookup(removal_root, table.key);
    if (node == nullptr) {
      continue;  // Dotted assignments without an explicit header.
    }
    if (!table.key.empty() && node->is_table() && node->as_table()->empty() && !node->as_table()->is_inline()) {
      auto bytes = snapshot.revision.bytes;
      const SourceIndex index(bytes);
      const auto begin = index.offset(node->source().begin);
      const auto end = index.offset(node->source().end);
      if (headerPath(std::string_view(bytes).substr(begin, end - begin)) == table.key) {
        bytes.erase(begin, end - begin);
        auto parsed = detail::parseSnapshot(bytes, snapshot.path, removal_root);
        if (parsed && lookup(removal_root, table.key) == nullptr) {
          snapshot = std::move(*parsed.value);
          continue;
        }
      }
    }
    return false;
  }
  return true;
}
}  // namespace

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
  if (!result.conflicts.empty()) {
    return result;
  }
  toml::table root;
  result = detail::patchScalars(current, batch, {}, ArrayComments::Keep, root);
  if (!result.snapshot) {
    return result;
  }
  if (!removeHeaders(*result.snapshot, tables, root)) {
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
                       const DocumentSchema& schema) try {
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
  const auto* disk = findValue(current, key);
  const auto* baseline = findValue(edit.baseline, key);
  const auto& reviewed = edit.reviewed ? *edit.reviewed : edit.baseline;
  // Reuse the latest formatting on a semantic match. After conflict review
  // the pending rows still refer to the original document, never disk indices.
  const auto& source = equivalent(disk, baseline) ? current : edit.baseline;
  TableSource input{source, toml::parse(source.revision.bytes)};
  auto original = entriesOf(input.root, source, key);
  if (!original) {
    return unsupported();
  }
  Entries expected;
  auto text = render(input, edit, *original.value, expected);
  if (!text) {
    return unsupported();
  }
  auto pending = applyTables(input, key, *text, expected);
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
  toml::table updated_root;
  auto patched = detail::patchScalars(current, scalars, {}, ArrayComments::Replace, updated_root);
  if (!patched.snapshot) {
    return patched;
  }
  if (!equivalent(disk, desired)) {
    if (patched.snapshot->revision != source.revision) {
      TableSource updated{*patched.snapshot, std::move(updated_root)};
      pending = applyTables(updated, key, *text, expected);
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
} catch (const toml::parse_error&) {
  SaveResult failed;
  failed.status = SaveStatus::UnsupportedPatch;
  failed.diagnostics = {error("invalid table snapshot", current.path)};
  return failed;
}
}  // namespace HoloNight::Config
