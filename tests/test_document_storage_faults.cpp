#include "../src/detail/file_descriptor.h"
#include "holonight/config/document.h"
#include "holonight/config/store.h"
#include "holonight/config/test_support.h"
#include "test.h"

#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
enum class Fault : std::uint8_t { None, Write, Zero, Partial, Close, Interrupt, FileSync, Rename, DirectorySync };
Fault fault = Fault::None;
int temporary_fd = -1;
int close_count = 0;
bool close_on_exec = false;
}  // namespace
// Executable-owned syscall interposition injects storage failures without adding
// test hooks or environment-driven failure behavior to the production library.
extern "C" ssize_t write(int __fd, const void* __buf, size_t __n) {
  if (fault == Fault::Close) {
    temporary_fd = __fd;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    close_on_exec = (::fcntl(__fd, F_GETFD) & FD_CLOEXEC) != 0;
  }
  if (fault == Fault::Zero) {
    return 0;
  }
  if (fault == Fault::Partial && __n > 1) {
    __n /= 2;
  }
  if (fault == Fault::Write) {
    errno = ENOSPC;
    return -1;
  }
  if (fault == Fault::Interrupt) {
    fault = Fault::None;
    errno = EINTR;
    return -1;
  }
  // Linux syscall is variadic; fixed arguments below match the kernel ABI.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  return ::syscall(SYS_write, __fd, __buf, __n);
}
extern "C" int close(int __fd) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const auto result = ::syscall(SYS_close, __fd);
  if (fault == Fault::Close && __fd == temporary_fd) {
    ++close_count;
    errno = EIO;
    return -1;
  }
  return static_cast<int>(result);
}
extern "C" int fsync(int __fd) {
  struct stat metadata{};
  if (::fstat(__fd, &metadata) != 0) {
    return -1;
  }
  if ((fault == Fault::DirectorySync && S_ISDIR(metadata.st_mode)) ||
      (fault == Fault::FileSync && S_ISREG(metadata.st_mode))) {
    errno = EIO;
    return -1;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  return static_cast<int>(::syscall(SYS_fsync, __fd));
}
extern "C" int rename(const char* __old, const char* __new) {
  if (fault == Fault::Rename) {
    errno = EACCES;
    return -1;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  return static_cast<int>(::syscall(SYS_rename, __old, __new));
}

TEST_CASE(document_storage_failures_distinguish_before_and_after_replacement) {
  using namespace HoloNight::Config;
  for (const auto injected : {
           Fault::Write,
           Fault::Zero,
           Fault::Partial,
           Fault::Close,
           Fault::FileSync,
           Fault::Rename,
           Fault::DirectorySync,
           Fault::Interrupt,
       }) {
    TestSupport::TemporaryDirectory directory;
    const auto path = directory.child("config.toml");
    {
      std::ofstream file(path);
      file << "x=1\n";
    }
    EXPECT_EQ(::chmod(path.c_str(), 0640), 0);
    close_count = 0;
    temporary_fd = -1;
    fault = injected;
    const auto saved =
        saveDocument(path, {{.key = {"x"}, .baseline = Value{std::int64_t{1}}, .pending = Value{std::int64_t{2}}}});
    fault = Fault::None;
    const bool replaced =
        injected == Fault::DirectorySync || injected == Fault::Interrupt || injected == Fault::Partial;
    if (injected == Fault::Close) {
      EXPECT_EQ(close_count, 1);
      EXPECT_TRUE(close_on_exec);
    }
    struct stat metadata{};
    EXPECT_EQ(::stat(path.c_str(), &metadata), 0);
    EXPECT_EQ(metadata.st_mode & 0777, 0640);
    temporary_fd = -1;
    EXPECT_EQ(saved.status, injected == Fault::DirectorySync ? SaveStatus::DurabilityFailure
                            : replaced                       ? SaveStatus::Success
                                                             : SaveStatus::StorageFailure);
    EXPECT_EQ(readDocument(path).value->revision.bytes, replaced ? "x=2\n" : "x=1\n");
    EXPECT_EQ(saved.snapshot.has_value(), replaced);
    for (const auto& entry : std::filesystem::directory_iterator(directory.path())) {
      EXPECT_FALSE(entry.path().filename().string().find(".tmp-") != std::string::npos);
    }
  }
}

TEST_CASE(staged_storage_failure_captures_previous_only_after_replacement) {
  using namespace HoloNight::Config;
  for (const auto injected :
       {Fault::Write, Fault::Zero, Fault::Close, Fault::FileSync, Fault::Rename, Fault::DirectorySync}) {
    TestSupport::TemporaryDirectory directory;
    const auto path = directory.child("config.toml");
    {
      std::ofstream file(path);
      file << "x=1\n";
    }
    fault = injected;
    const auto staged =
        stageDocument(path, {{.key = {"x"}, .baseline = Value{std::int64_t{1}}, .pending = Value{std::int64_t{2}}}});
    fault = Fault::None;
    const bool replaced = injected == Fault::DirectorySync;
    EXPECT_EQ(staged.result.status, replaced ? SaveStatus::DurabilityFailure : SaveStatus::StorageFailure);
    EXPECT_EQ(staged.previous.has_value(), replaced);
    if (staged.previous) {
      EXPECT_EQ(staged.previous->revision.bytes, "x=1\n");
    }
  }
}

TEST_CASE(table_storage_failure_preserves_locked_snapshot_contract) {
  using namespace HoloNight::Config;
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("tables.toml");
  const TableEdit edit{
      .key = {"nested", "quoted.key"},
      .baseline = *readDocument(path).value,
      .rows = {{.fields = {{{"name"}, std::string{"A"}}}}},
      .reviewed = std::nullopt,
  };
  fault = Fault::Rename;
  const auto failed = saveTables(path, edit);
  fault = Fault::None;
  EXPECT_EQ(failed.status, SaveStatus::StorageFailure);
  EXPECT_FALSE(std::filesystem::exists(path));
  fault = Fault::DirectorySync;
  const auto committed = saveTables(path, edit);
  fault = Fault::None;
  EXPECT_EQ(committed.status, SaveStatus::DurabilityFailure);
  EXPECT_EQ(committed.snapshot->revision, readDocument(path).value->revision);
  fault = Fault::Write;
  const auto same = saveTables(path, edit);
  fault = Fault::None;
  EXPECT_EQ(same.status, SaveStatus::Success);
}

TEST_CASE(legacy_writer_handles_short_writes_and_close_failures) {
  using namespace HoloNight::Config;
  for (auto injected : {Fault::Zero, Fault::Close, Fault::Interrupt, Fault::Partial, Fault::FileSync, Fault::Rename}) {
    TestSupport::TemporaryDirectory directory;
    auto path = directory.child("appearance.toml");
    EXPECT_TRUE(writeAtomically(defaults(), path));
    auto changed = defaults();
    changed.theme.accent = "red";
    temporary_fd = -1;
    fault = injected;
    auto saved = writeAtomically(changed, path);
    fault = Fault::None;
    const bool success = injected == Fault::Partial || injected == Fault::Interrupt;
    EXPECT_EQ(saved.hasValue(), success);
    EXPECT_EQ(load(path).value->appearance, success ? changed : defaults());
    for (const auto& entry : std::filesystem::directory_iterator(directory.path())) {
      EXPECT_EQ(entry.path(), path);
    }
  }
}

TEST_CASE(descriptor_moves_release_exactly_one_owner) {
  using HoloNight::Config::detail::Descriptor;
  Descriptor target(::dup(STDOUT_FILENO));
  const int displaced = target.get();
  int original = -1;
  {
    Descriptor source(::dup(STDOUT_FILENO));
    original = source.get();
    EXPECT_TRUE(original >= 0 && displaced >= 0);
    Descriptor moved(std::move(source));
    target = std::move(moved);
  }
  // Both previous owners have been destroyed, and the new owner still holds the file.
  EXPECT_EQ(target.get(), original);
  struct stat metadata{};
  EXPECT_EQ(::fstat(original, &metadata), 0);
  EXPECT_EQ(::fstat(displaced, &metadata), -1);
  EXPECT_EQ(errno, EBADF);
  EXPECT_TRUE(target.close());
  EXPECT_EQ(target.get(), -1);
  EXPECT_EQ(::fstat(original, &metadata), -1);
  EXPECT_EQ(errno, EBADF);
}
