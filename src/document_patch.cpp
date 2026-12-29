#include "detail/document_internal.h"
#include "detail/source_index.h"
#include "holonight/config/limits.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <type_traits>

namespace HoloNight::Config {
using detail::contentStart;
using detail::encode;
using detail::equivalent;
using detail::error;
using detail::findValue;
using detail::hasErrors;
using detail::headerPath;
using detail::keyText;
using detail::pointer;
using detail::Replacement;
using detail::valueOf;
namespace detail {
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

}  // namespace detail
namespace {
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
        ++i;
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
      ++i;
    }
  }
  return result;
}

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

std::map<KeyPath, std::size_t> insertionPoints(const DocumentSnapshot& current) {
  const std::string_view bytes = current.revision.bytes;
  std::map<KeyPath, std::size_t> points;
  std::vector<SourceSpan> spans;
  for (const auto& [key, entry] : current.overrides) {
    const auto span = entry.source;
    if (bytes.substr(span.begin, span.end - span.begin).find('\n') != std::string_view::npos) {
      spans.push_back(span);
    }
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
      if (auto path = headerPath(bytes.substr(line, next - line))) {
        points.emplace(std::move(*path), next);
      }
    }
    line = next;
  }
  return points;
}

void planInsertions(const DocumentSnapshot& current, const std::map<KeyPath, std::string>& insertions,
                    std::vector<Replacement>& replacements) {
  if (insertions.empty()) {
    return;
  }
  const auto& original = current.revision.bytes;
  const std::string newline = original.find("\r\n") == std::string::npos ? "\n" : "\r\n";
  std::map<KeyPath, std::size_t> points;
  if (!insertions.rbegin()->first.empty()) {
    points = insertionPoints(current);
  }
  points[{}] = contentStart(original);
  std::map<std::size_t, std::string> groups;
  for (const auto& [parent, text] : insertions) {
    const auto found = points.find(parent);
    const auto pos = found == points.end() ? original.size() : found->second;
    auto& group = groups[pos];
    if (pos != contentStart(original) && original[pos - 1] != '\n') {
      group += newline;
    }
    if (found == points.end()) {
      group += '[' + keyText(parent) + ']' + newline;
    }
    group += text;
  }
  for (auto& [pos, text] : groups) {
    replacements.push_back({.span = {.begin = pos, .end = pos}, .text = std::move(text)});
  }
}

Result<DocumentSnapshot> applyReplacements(const DocumentSnapshot& current, std::vector<Replacement>& replacements,
                                           const EditBatch& batch, toml::table& root) {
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
  auto parsed = detail::parseSnapshot(candidate, current.path, root);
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
  toml::table root;
  return detail::patchScalars(current, edits, schema, comments, root);
}

SaveResult detail::patchScalars(const DocumentSnapshot& current, const EditBatch& edits, const DocumentSchema& schema,
                                ArrayComments comments, toml::table& root) {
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
  auto parsed = applyReplacements(current, replacements, *batch.value, root);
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
}  // namespace HoloNight::Config
