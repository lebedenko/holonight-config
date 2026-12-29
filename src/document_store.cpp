#include "detail/document_internal.h"
#include "detail/file_descriptor.h"
#include "holonight/config/document.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace HoloNight::Config {
namespace {
bool requireDirectory(const std::filesystem::path& path, std::error_code& error) {
  if (std::filesystem::is_directory(path, error)) {
    return true;
  }
  if (!error) {
    error = std::make_error_code(std::errc::not_a_directory);
  }
  return false;
}

bool prependLinkTarget(const std::filesystem::path& candidate, std::filesystem::path& resolved,
                       std::deque<std::filesystem::path>& pending, std::error_code& error) {
  auto target = std::filesystem::read_symlink(candidate, error);
  if (error) {
    return false;
  }
  if (target.is_absolute()) {
    resolved = target.root_path();
    target = target.relative_path();
  }
  for (auto part = target.end(); part != target.begin();) {
    --part;
    pending.push_front(*part);
  }
  return true;
}

// weakly_canonical cannot resolve every dangling link. Walk components so writes
// can create the target while retaining an existing link, including directory links.
std::filesystem::path resolveTarget(const std::filesystem::path& path, std::error_code& error) {
  const auto absolute = std::filesystem::absolute(path, error);
  if (error) {
    return {};
  }
  auto resolved = absolute.root_path();
  const auto relative = absolute.relative_path();
  std::deque<std::filesystem::path> pending(relative.begin(), relative.end());
  int links = 0;
  constexpr int kMaximumLinks = 40;
  while (!pending.empty()) {
    const auto component = pending.front();
    pending.pop_front();
    if (component.empty()) {
      continue;
    }
    if (component == "." || component == "..") {
      if (!requireDirectory(resolved, error)) {
        return {};
      }
      if (component == "..") {
        resolved = resolved.parent_path();
      }
      continue;
    }
    const auto candidate = resolved / component;
    const auto status = std::filesystem::symlink_status(candidate, error);
    if (error == std::errc::no_such_file_or_directory) {
      error.clear();
    }
    if (error) {
      return {};
    }
    if (!std::filesystem::is_symlink(status)) {
      resolved = candidate;
      continue;
    }
    if (++links > kMaximumLinks) {
      error = std::make_error_code(std::errc::too_many_symbolic_link_levels);
      return {};
    }
    if (!prependLinkTarget(candidate, resolved, pending, error)) {
      return {};
    }
  }
  return resolved;
}

using detail::Descriptor;
SaveResult failure(SaveStatus status, std::string message, const std::filesystem::path& path) {
  SaveResult result;
  result.status = status;
  result.diagnostics.push_back({
      .code = ErrorCode::AtomicWriteError,
      .severity = Severity::Error,
      .message = std::move(message),
      .path = path,
      .position = std::nullopt,
  });
  return result;
}
SaveResult storageError(std::string_view operation, const std::filesystem::path& path) {
  const int error_number = errno;
  return failure(SaveStatus::StorageFailure, std::string{operation} + ": " + std::strerror(error_number), path);
}
SaveResult replaceDocument(const std::filesystem::path& path, const std::filesystem::path& target,
                           const DocumentSnapshot& current, SaveResult patched) {
  struct stat metadata{};
  mode_t mode = 0600;
  if (current.revision.exists) {
    if (::stat(target.c_str(), &metadata) != 0) {
      return storageError("inspect configuration permissions", path);
    }
    mode = metadata.st_mode & 07777;
  }
  std::error_code error;
  detail::TemporaryFile temporary(target);
  if (temporary.get() < 0) {
    return storageError("create configuration temporary file", path);
  }
  if (!temporary.writeAll(patched.snapshot->revision.bytes)) {
    return storageError("write configuration temporary file", path);
  }
  if (::fchmod(temporary.get(), mode) != 0) {
    return storageError("preserve configuration permissions", path);
  }
  if (!temporary.flushAndClose()) {
    return storageError("sync or close configuration temporary file", path);
  }
  // POSIX open() is variadic even without O_CREAT.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  Descriptor directory(::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (directory.get() < 0) {
    return storageError("open configuration directory", path);
  }
  // Check both exact bytes/existence and the symlink target immediately before replacement.
  const auto latest = detail::readRevision(target);
  if (!latest || *latest.value != current.revision || resolveTarget(path, error) != target || error) {
    return failure(SaveStatus::RevisionChanged, "configuration changed before replacement", path);
  }
  struct stat latest_metadata{};
  if (current.revision.exists &&
      (::stat(target.c_str(), &latest_metadata) != 0 || latest_metadata.st_mode != metadata.st_mode ||
       latest_metadata.st_ino != metadata.st_ino || latest_metadata.st_dev != metadata.st_dev)) {
    return failure(SaveStatus::RevisionChanged, "configuration metadata changed before replacement", path);
  }
  if (::rename(temporary.path().c_str(), target.c_str()) != 0) {
    return storageError("replace configuration", path);
  }
  temporary.release();
  patched.snapshot->path = path;
  if (::fsync(directory.get()) != 0) {
    auto result = storageError("sync configuration directory after replacement", path);
    result.status = SaveStatus::DurabilityFailure;
    result.snapshot = std::move(patched.snapshot);
    result.diagnostics.insert(result.diagnostics.end(), patched.diagnostics.begin(), patched.diagnostics.end());
    return result;
  }
  return patched;
}
}  // namespace

namespace {
SaveResult prepareRestore(const DocumentSnapshot& previous, const DocumentSchema& schema) {
  auto parsed = previous.revision.exists ? parseDocument(previous.revision.bytes, previous.path)
                                         : Result<DocumentSnapshot>::success(DocumentSnapshot{});
  SaveResult result;
  if (!parsed) {
    result.status = SaveStatus::Invalid;
    result.diagnostics = std::move(parsed.diagnostics);
    return result;
  }
  result.diagnostics = validateDocument(*parsed.value, schema);
  const bool invalid =
      std::ranges::any_of(result.diagnostics, [](const auto& item) { return item.severity == Severity::Error; });
  result.status = invalid ? SaveStatus::Invalid : SaveStatus::Success;
  if (!invalid) {
    result.snapshot = std::move(parsed.value);
  }
  return result;
}

SaveResult removeDocument(const std::filesystem::path& path, const std::filesystem::path& target,
                          const DocumentSnapshot& current, SaveResult result) {
  if (!current.revision.exists) {
    return result;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  Descriptor directory(::open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (directory.get() < 0) {
    return storageError("open rollback directory", path);
  }
  std::error_code error;
  const auto latest = detail::readRevision(target);
  if (!latest || *latest.value != current.revision || resolveTarget(path, error) != target || error) {
    return failure(SaveStatus::RevisionChanged, "configuration changed before rollback removal", path);
  }
  if (::unlink(target.c_str()) != 0) {
    return storageError("remove staged configuration", path);
  }
  result.snapshot->path = path;
  if (::fsync(directory.get()) != 0) {
    auto failed = storageError("sync directory after rollback removal", path);
    failed.status = SaveStatus::DurabilityFailure;
    failed.snapshot = std::move(result.snapshot);
    return failed;
  }
  return result;
}
}  // namespace

namespace {
struct Restore {
  std::reference_wrapper<const DocumentRevision> staged;
  std::reference_wrapper<const DocumentSnapshot> previous;
};
struct UpdateRequest {
  std::reference_wrapper<const EditBatch> edits;
  std::reference_wrapper<const DocumentSchema> schema;
  std::variant<ArrayComments, std::reference_wrapper<const NamedTableEdits>, std::reference_wrapper<const TableEdit>,
               Restore>
      operation = ArrayComments::Replace;
  std::optional<DocumentSnapshot>* before = nullptr;
};

bool rollbackTargetMatches(const std::filesystem::path& target, const Restore& restore) {
  std::error_code error;
  const auto& previous = restore.previous.get().path;
  return !previous.empty() && std::filesystem::absolute(previous, error).lexically_normal() == target && !error;
}

SaveResult prepareUpdate(const DocumentSnapshot& current, const UpdateRequest& request) {
  const auto& [edits, schema, operation, before] = request;
  if (const auto* restore = std::get_if<Restore>(&operation)) {
    return prepareRestore(restore->previous, schema);
  }
  if (const auto* comments = std::get_if<ArrayComments>(&operation)) {
    return patchDocument(current, edits, schema, *comments);
  }
  if (const auto* named = std::get_if<std::reference_wrapper<const NamedTableEdits>>(&operation)) {
    return patchNamedTables(current, named->get(), edits, schema);
  }
  auto result = patchTables(current, std::get<std::reference_wrapper<const TableEdit>>(operation).get(), edits, schema);
  if (result.status == SaveStatus::Conflict) {
    result.snapshot = current;
  }
  return result;
}

SaveResult readFailure(std::vector<Diagnostic> diagnostics) {
  SaveResult result;
  result.diagnostics = std::move(diagnostics);
  result.status =
      std::ranges::any_of(result.diagnostics, [](const auto& item) { return item.code == ErrorCode::IoError; })
          ? SaveStatus::StorageFailure
          : SaveStatus::Invalid;
  return result;
}

SaveResult updateDocument(const std::filesystem::path& path, const UpdateRequest& request) {
  const auto* restore = std::get_if<Restore>(&request.operation);
  if (path.empty() || path.filename().empty()) {
    return failure(SaveStatus::StorageFailure, "empty configuration destination", path);
  }
  std::error_code error;
  const auto target = resolveTarget(path, error);
  if (error) {
    return failure(SaveStatus::StorageFailure, error.message(), path);
  }
  if (restore != nullptr && !rollbackTargetMatches(target, *restore)) {
    return failure(SaveStatus::RevisionChanged, "staged configuration target changed; rollback refused", path);
  }
  auto initial = readDocument(target);
  if (!initial) {
    return readFailure(std::move(initial.diagnostics));
  }
  std::filesystem::create_directories(target.parent_path(), error);
  if (error) {
    return failure(SaveStatus::StorageFailure, error.message(), path);
  }
  const auto lock_path = target.string() + ".lock";
  // open() requires a mode argument with O_CREAT.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  Descriptor lock(::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (lock.get() < 0) {
    return storageError("open configuration lock", path);
  }
  while (::flock(lock.get(), LOCK_EX) != 0) {
    if (errno != EINTR) {
      return storageError("lock configuration", path);
    }
  }
  if (resolveTarget(path, error) != target || error) {
    return failure(SaveStatus::RevisionChanged, "configuration target changed", path);
  }
  auto current = readDocument(target);
  if (!current) {
    return readFailure(std::move(current.diagnostics));
  }
  if (restore != nullptr && current.value->revision != restore->staged.get()) {
    return failure(SaveStatus::RevisionChanged, "staged document changed; rollback refused", path);
  }
  auto patched = prepareUpdate(*current.value, request);
  if (restore != nullptr && !restore->previous.get().revision.exists && patched.status == SaveStatus::Success) {
    return removeDocument(path, target, *current.value, std::move(patched));
  }
  if (patched.status != SaveStatus::Success) {
    return patched;
  }
  if (patched.snapshot->revision.bytes == current.value->revision.bytes) {
    // A missing document must stay missing on an empty edit.
    patched.snapshot->revision.exists = current.value->revision.exists;
  } else {
    patched = replaceDocument(path, target, *current.value, std::move(patched));
  }
  if (request.before != nullptr &&
      (patched.status == SaveStatus::Success || patched.status == SaveStatus::DurabilityFailure)) {
    *request.before = std::move(current.value);
  }
  return patched;
}
}  // namespace

Result<std::filesystem::path> resolveDocumentTarget(const std::filesystem::path& path) {
  if (path.empty()) {
    return Result<std::filesystem::path>::failure({
        {
            .code = ErrorCode::PathUnavailable,
            .severity = Severity::Error,
            .message = "empty configuration path",
            .path = path,
            .position = std::nullopt,
        },
    });
  }
  std::error_code error;
  auto target = resolveTarget(path, error);
  if (error) {
    return Result<std::filesystem::path>::failure({
        {
            .code = ErrorCode::IoError,
            .severity = Severity::Error,
            .message = error.message(),
            .path = path,
            .position = std::nullopt,
        },
    });
  }
  return Result<std::filesystem::path>::success(std::move(target));
}

SaveResult saveDocument(const std::filesystem::path& path, const EditBatch& edits, const DocumentSchema& schema) {
  return updateDocument(path, {.edits = edits, .schema = schema});
}
SaveResult saveDocument(const std::filesystem::path& path, const EditBatch& edits, const DocumentSchema& schema,
                        ArrayComments comments) {
  return updateDocument(path, {.edits = edits, .schema = schema, .operation = comments});
}
SaveResult saveNamedTables(const std::filesystem::path& path, const NamedTableEdits& tables, const EditBatch& edits,
                           const DocumentSchema& schema) {
  return updateDocument(path, {.edits = edits, .schema = schema, .operation = std::cref(tables)});
}
SaveResult saveTables(const std::filesystem::path& path, const TableEdit& tables, const EditBatch& edits,
                      const DocumentSchema& schema) {
  return updateDocument(path, {.edits = edits, .schema = schema, .operation = std::cref(tables)});
}
StagedSaveResult stageDocument(const std::filesystem::path& path, const EditBatch& edits,
                               const DocumentSchema& schema) {
  StagedSaveResult staged;
  staged.result = updateDocument(path, {.edits = edits, .schema = schema, .before = &staged.previous});
  return staged;
}
SaveResult restoreDocument(const std::filesystem::path& path, const DocumentRevision& staged,
                           const DocumentSnapshot& previous, const DocumentSchema& schema) {
  const EditBatch empty;
  return updateDocument(
      path, {.edits = empty, .schema = schema, .operation = Restore{.staged = staged, .previous = previous}});
}
}  // namespace HoloNight::Config
