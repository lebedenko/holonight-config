#pragma once

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace HoloNight::Config::detail {
class Descriptor {
 public:
  explicit Descriptor(int value = -1) noexcept : value_(value) {}
  ~Descriptor() noexcept { static_cast<void>(close()); }
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  Descriptor(Descriptor&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
  Descriptor& operator=(Descriptor&& other) noexcept {
    if (this != &other) {
      static_cast<void>(close());
      value_ = std::exchange(other.value_, -1);
    }
    return *this;
  }
  [[nodiscard]] int get() const noexcept { return value_; }
  // Linux releases the descriptor even when close reports a delayed write error.
  [[nodiscard]] bool close() noexcept { return value_ < 0 || ::close(std::exchange(value_, -1)) == 0; }

 private:
  int value_;
};

class TemporaryFile {
 public:
  explicit TemporaryFile(const std::filesystem::path& destination)
      : path_((destination.parent_path() / ("." + destination.filename().string() + ".tmp-XXXXXX")).string()),
        descriptor_(::mkostemp(path_.data(), O_CLOEXEC)) {
    if (descriptor_.get() < 0) {
      path_.clear();
    }
  }
  ~TemporaryFile() noexcept {
    if (!path_.empty()) {
      ::unlink(path_.c_str());
    }
  }
  TemporaryFile(const TemporaryFile&) = delete;
  TemporaryFile& operator=(const TemporaryFile&) = delete;
  TemporaryFile(TemporaryFile&&) = delete;
  TemporaryFile& operator=(TemporaryFile&&) = delete;
  [[nodiscard]] int get() const noexcept { return descriptor_.get(); }
  [[nodiscard]] const std::string& path() const noexcept { return path_; }
  void release() noexcept { path_.clear(); }
  [[nodiscard]] bool writeAll(std::string_view remaining) const {
    while (!remaining.empty()) {
      const auto written = ::write(get(), remaining.data(), remaining.size());
      if (written < 0 && errno == EINTR) {
        continue;
      }
      if (written <= 0) {
        if (written == 0) {
          errno = EIO;
        }
        return false;
      }
      remaining.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
  }
  [[nodiscard]] bool flushAndClose() { return ::fsync(get()) == 0 && descriptor_.close(); }

 private:
  std::string path_;
  Descriptor descriptor_;
};
}  // namespace HoloNight::Config::detail
