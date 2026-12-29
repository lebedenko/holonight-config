#pragma once

#include <algorithm>
#include <string_view>
#include <toml++/toml.hpp>
#include <vector>

namespace HoloNight::Config::detail {
inline std::size_t contentStart(std::string_view bytes) { return bytes.starts_with("\xEF\xBB\xBF") ? 3U : 0U; }

// Positions are one-based Unicode columns. Only non-ASCII lines need a
// column map. The view and all its offsets belong to one immutable revision.
class SourceIndex {
 public:
  explicit SourceIndex(std::string_view bytes) : bytes_(bytes) {
    lines_.push_back({.start = contentStart(bytes), .columns = {}});
    for (auto i = contentStart(bytes); i < bytes.size(); ++i) {
      const auto byte = static_cast<unsigned char>(bytes[i]);
      auto& line = lines_.back();
      if (byte >= 0x80U && line.columns.empty()) {
        for (auto j = line.start; j < i; ++j) {
          line.columns.push_back(j);
        }
      }
      if ((byte & 0xC0U) != 0x80U && (!line.columns.empty() || byte >= 0x80U)) {
        line.columns.push_back(i);
      }
      if (bytes[i] == '\n') {
        lines_.push_back({.start = i + 1, .columns = {}});
      }
    }
  }

  [[nodiscard]] std::size_t offset(toml::source_position pos) const {
    if (pos.line == 0 || pos.line > lines_.size() || pos.column == 0) {
      return bytes_.size();
    }
    const auto& line = lines_[pos.line - 1];
    const auto column = pos.column - 1U;
    if (line.columns.empty()) {
      return std::min(bytes_.size(), line.start + column);
    }
    if (column < line.columns.size()) {
      return line.columns[column];
    }
    return pos.line < lines_.size() ? lines_[pos.line].start : bytes_.size();
  }

 private:
  struct Line {
    std::size_t start;
    std::vector<std::size_t> columns;
  };
  std::string_view bytes_;
  std::vector<Line> lines_;
};
}  // namespace HoloNight::Config::detail
