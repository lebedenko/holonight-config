#pragma once

#include "holonight/config/diagnostic.h"

#include <optional>
#include <utility>
#include <vector>

namespace HoloNight::Config {

template <typename T>
struct Result {
  std::optional<T> value;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool hasValue() const noexcept { return value.has_value(); }
  [[nodiscard]] explicit operator bool() const noexcept { return hasValue(); }

  [[nodiscard]] static Result success(T result, std::vector<Diagnostic> notes = {}) {
    Result output{.value = std::move(result), .diagnostics = {}};
    output.diagnostics = std::move(notes);
    return output;
  }

  [[nodiscard]] static Result failure(std::vector<Diagnostic> errors) {
    Result output;
    output.diagnostics = std::move(errors);
    return output;
  }
};

}  // namespace HoloNight::Config
