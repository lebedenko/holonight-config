#include "detail/document_internal.h"

#include <algorithm>
#include <cmath>

namespace HoloNight::Config {
using detail::error;
using detail::findValue;
using detail::keyText;
using detail::pointer;
namespace detail {
Diagnostic error(std::string message, const std::filesystem::path& path) {
  return {
      .code = ErrorCode::ValidationError,
      .severity = Severity::Error,
      .message = std::move(message),
      .path = path.empty() ? std::nullopt : std::optional{path},
      .position = std::nullopt,
  };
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

}  // namespace detail
std::optional<Value> DocumentSnapshot::value(const KeyPath& key) const {
  const auto found = overrides.find(key);
  return found == overrides.end() ? std::nullopt : std::optional{found->second.value};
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

}  // namespace HoloNight::Config
