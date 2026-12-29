#include "holonight/config/store.h"

#include "detail/file_descriptor.h"
#include "holonight/config/appearance_document.h"
#include "holonight/config/codec.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace HoloNight::Config {
namespace {

Diagnostic fileDiagnostic(ErrorCode code, std::string message, const std::filesystem::path& path) {
  return Diagnostic{
      .code = code,
      .severity = Severity::Error,
      .message = std::move(message),
      .path = path,
      .position = std::nullopt,
  };
}

std::string systemMessage(std::string_view operation, int error_number) {
  return std::string{operation} + ": " + std::error_code{error_number, std::generic_category()}.message();
}

}  // namespace

Result<LoadedAppearance> load(const std::filesystem::path& path) {
  std::error_code filesystem_error;
  if (!std::filesystem::exists(path, filesystem_error)) {
    if (filesystem_error) {
      return Result<LoadedAppearance>::failure({
          fileDiagnostic(ErrorCode::IoError, "failed to inspect appearance file: " + filesystem_error.message(), path),
      });
    }
    return Result<LoadedAppearance>::success(
        LoadedAppearance{.appearance = defaults(), .origin = LoadOrigin::Default},
        {
            Diagnostic{
                .code = ErrorCode::Missing,
                .severity = Severity::Info,
                .message = "appearance file is missing; shared defaults are active",
                .path = path,
                .position = std::nullopt,
            },
        });
  }

  const std::uintmax_t size = std::filesystem::file_size(path, filesystem_error);
  if (filesystem_error) {
    return Result<LoadedAppearance>::failure(
        {fileDiagnostic(ErrorCode::IoError, "failed to inspect appearance file: " + filesystem_error.message(), path)});
  }
  if (size > kMaximumDocumentBytes) {
    return Result<LoadedAppearance>::failure(
        {fileDiagnostic(ErrorCode::TooLarge, "appearance document exceeds 65536 bytes", path)});
  }

  std::ifstream input{path, std::ios::binary};
  if (!input) {
    return Result<LoadedAppearance>::failure(
        {fileDiagnostic(ErrorCode::IoError, "failed to open appearance file", path)});
  }
  std::string document;
  document.reserve(static_cast<std::size_t>(size));
  std::array<char, 8192> buffer{};
  while (input) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    document.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
    if (document.size() > kMaximumDocumentBytes) {
      return Result<LoadedAppearance>::failure(
          {fileDiagnostic(ErrorCode::TooLarge, "appearance document exceeds 65536 bytes", path)});
    }
  }
  if (input.bad()) {
    return Result<LoadedAppearance>::failure(
        {fileDiagnostic(ErrorCode::IoError, "failed to read appearance file", path)});
  }

  auto snapshot = parseDocument(document, path);
  if (!snapshot) {
    return Result<LoadedAppearance>::failure(std::move(snapshot.diagnostics));
  }
  auto parsed = decodeAppearanceDocument(*snapshot.value);
  if (!parsed) {
    return Result<LoadedAppearance>::failure(std::move(parsed.diagnostics));
  }
  return Result<LoadedAppearance>::success(
      LoadedAppearance{.appearance = std::move(parsed.value->appearance), .origin = LoadOrigin::File},
      std::move(parsed.diagnostics));
}

Result<LoadedAppearance> load(const Environment& environment) {
  Result<std::filesystem::path> path = resolveAppearancePath(environment);
  if (!path) {
    return Result<LoadedAppearance>::failure(std::move(path.diagnostics));
  }
  return load(*path.value);
}

Result<LoadedAppearance> load() { return load(processEnvironment()); }

Result<std::filesystem::path> writeAtomically(const Appearance& appearance, const std::filesystem::path& path) {
  if (path.empty() || path.filename().empty()) {
    return Result<std::filesystem::path>::failure(
        {fileDiagnostic(ErrorCode::AtomicWriteError, "appearance destination path is empty", path)});
  }

  Result<std::string> encoded = serialize(appearance);
  if (!encoded) {
    for (Diagnostic& item : encoded.diagnostics) {
      item.path = path;
    }
    return Result<std::filesystem::path>::failure(std::move(encoded.diagnostics));
  }

  const std::filesystem::path directory = path.parent_path().empty() ? "." : path.parent_path();
  std::error_code filesystem_error;
  std::filesystem::create_directories(directory, filesystem_error);
  if (filesystem_error) {
    return Result<std::filesystem::path>::failure({
        fileDiagnostic(ErrorCode::AtomicWriteError,
                       "failed to create appearance directory: " + filesystem_error.message(), path),
    });
  }

  const auto failed = [&](std::string_view operation) {
    const int error_number = errno;
    return Result<std::filesystem::path>::failure({
        fileDiagnostic(ErrorCode::AtomicWriteError, systemMessage(operation, error_number), path),
    });
  };
  detail::TemporaryFile temporary(path);
  if (temporary.get() < 0) {
    return failed("failed to create temporary file");
  }
  if (!temporary.writeAll(*encoded.value)) {
    return failed("failed to write temporary file");
  }
  if (!temporary.flushAndClose()) {
    return failed("failed to flush temporary file");
  }
  if (::rename(temporary.path().c_str(), path.c_str()) != 0) {
    return failed("failed to replace appearance file");
  }
  temporary.release();
  return Result<std::filesystem::path>::success(path);
}

}  // namespace HoloNight::Config
