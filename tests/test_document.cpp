#include "holonight/config/appearance_document.h"
#include "holonight/config/codec.h"
#include "holonight/config/document.h"
#include "holonight/config/store.h"
#include "holonight/config/test_support.h"
#include "test.h"

#include <array>
#include <fstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace HoloNight::Config;
namespace {
DocumentSnapshot snapshot(std::string_view bytes) {
  auto parsed = parseDocument(bytes);
  EXPECT_TRUE(parsed);
  return *parsed.value;
}
Edit set(const DocumentSnapshot& baseline, const KeyPath& key, Value value) {
  return {.key = key, .baseline = baseline.value(key), .pending = std::move(value)};
}
void write(const std::filesystem::path& path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary);
  file << bytes;
  EXPECT_TRUE(file.good());
}
}  // namespace

TEST_CASE(document_preserves_unrelated_bytes_and_value_comments) {
  const std::string original =
      "# heading\r\n\"quoted.key\" = 0x10 # keep\r\n[theme] # section\r\n"
      "accent  =  'blue' # accent\r\nunknown = { x = 1, y = '☾' }\r\n"
      "list = [1, # item\r\n 2]\r\ntext = '''first\r\n[not.a.header]\r\nlast'''\r\n"
      "[[items]]\r\nname = 'one'\r\n[[items]]\r\nname = 'two'\r\n";
  const auto baseline = snapshot(original);
  const auto saved = patchDocument(baseline, {
                                                 set(baseline, {"theme", "accent"}, std::string{"red"}),
                                                 set(baseline, {"quoted.key"}, std::int64_t{17}),
                                             });
  EXPECT_EQ(saved.status, SaveStatus::Success);
  auto expected = original;
  expected.replace(expected.find("0x10"), 4, "17");
  expected.replace(expected.find("'blue'"), 6, "'red'");
  // toml++ emits literal strings when no escaping is required.
  EXPECT_EQ(saved.snapshot->revision.bytes, expected);
}

TEST_CASE(document_unicode_source_columns_and_multiline_values) {
  const auto baseline = snapshot("\"☾\" = 'old' # Unicode key\nx = \"\"\"line\nline\"\"\" # text\ny=1\n");
  const auto saved =
      patchDocument(baseline, {set(baseline, {"☾"}, std::string{"new"}), set(baseline, {"x"}, std::string{"single"})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "\"☾\" = 'new' # Unicode key\nx = 'single' # text\ny=1\n");
}

TEST_CASE(document_reset_retains_comments_and_sections) {
  const auto baseline = snapshot("# above\n[theme] # section\n  accent = 'blue' # user note\nother=1\n");
  const auto saved = patchDocument(
      baseline,
      {{.key = {"theme", "accent"}, .baseline = baseline.value({"theme", "accent"}), .pending = std::nullopt}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "# above\n[theme] # section\n # user note\nother=1\n");
}

TEST_CASE(document_insertions_decode_quoted_section_paths) {
  const auto baseline = snapshot("['a.b'] # heading\r\nx=1\r\n");
  auto saved = patchDocument(baseline, {set(baseline, {"a.b", "y.z"}, true)});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "['a.b'] # heading\r\n'y.z' = true\r\nx=1\r\n");
  saved = patchDocument(baseline, {set(baseline, {"new", "value"}, std::int64_t{7})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->value({"new", "value"}), std::optional<Value>{std::int64_t{7}});
}

TEST_CASE(document_inline_tables_and_arrays_are_whole_values) {
  const auto baseline = snapshot("inline = { x=1, y=2 } # untouched\narray=[1,2] # list\n");
  EXPECT_EQ(baseline.value({"inline", "x"}), std::optional<Value>{std::int64_t{1}});
  EXPECT_TRUE(baseline.overrides.contains({"inline", "y"}));
  auto saved = patchDocument(baseline, {set(baseline, {"array"}, AggregateValue{"[3, 4]"})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_TRUE(saved.snapshot->revision.bytes.starts_with("inline = { x=1, y=2 } # untouched\n"));
  saved = patchDocument(baseline, {set(baseline, {"inline", "x"}, std::int64_t{3})});
  EXPECT_EQ(saved.status, SaveStatus::UnsupportedPatch);
  EXPECT_FALSE(saved.snapshot);
}

TEST_CASE(document_unsupported_aot_patch_and_bad_literals_fail_unchanged) {
  TestSupport::TemporaryDirectory directory;
  auto path = directory.child("config.toml");
  const std::string original = "[[items]]\nx=1\n[[items]]\nx=2\n";
  write(path, original);
  const auto baseline = *readDocument(path).value;
  const auto saved = saveDocument(path, {set(baseline, {"items"}, AggregateValue{"[{x=3}]"})});
  EXPECT_EQ(saved.status, SaveStatus::UnsupportedPatch);
  EXPECT_EQ(readDocument(path).value->revision.bytes, original);
  const auto bad = patchDocument(
      snapshot("x=1\n"), {{.key = {"x"}, .baseline = Value{std::int64_t{1}}, .pending = Value{AggregateValue{"["}}}});
  EXPECT_EQ(bad.status, SaveStatus::UnsupportedPatch);
}

TEST_CASE(document_three_way_merge_converges_and_reports_conflict_values) {
  const auto baseline = snapshot("x=1\ny=2\n");
  const auto current = snapshot("x=1\ny=3 # external\n");
  auto saved = patchDocument(current, {set(baseline, {"x"}, std::int64_t{4})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "x=4\ny=3 # external\n");
  saved = patchDocument(current, {set(baseline, {"y"}, std::int64_t{3})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  saved = patchDocument(current, {set(baseline, {"y"}, std::int64_t{4})});
  EXPECT_EQ(saved.status, SaveStatus::Conflict);
  EXPECT_EQ(saved.conflicts.size(), 1U);
  EXPECT_EQ(saved.conflicts.front().baseline, baseline.value({"y"}));
  EXPECT_EQ(saved.conflicts.front().disk, current.value({"y"}));
  EXPECT_EQ(saved.conflicts.front().pending, std::optional<Value>{std::int64_t{4}});
  saved = patchDocument(current, {{.key = {"y"}, .baseline = baseline.value({"y"}), .pending = std::nullopt}});
  EXPECT_EQ(saved.status, SaveStatus::Conflict);
}

TEST_CASE(document_schema_rejects_invalid_current_and_candidate_values) {
  DocumentSchema schema{
      .fields =
          {
              {
                  .key = {"x"},
                  .default_value = Value{std::int64_t{1}},
                  .description = "positive",
                  .reload = ReloadPolicy::Live,
                  .validate =
                      [](const Value& value) {
                        if (std::get<std::int64_t>(value) > 0) {
                          return std::vector<Diagnostic>{};
                        }
                        return std::vector<Diagnostic>{{.message = "must be positive"}};
                      },
              },
          },
      .validate_domain = {},
  };
  const auto baseline = snapshot("x=1\n");
  EXPECT_EQ(patchDocument(baseline, {set(baseline, {"x"}, std::int64_t{-1})}, schema).status, SaveStatus::Invalid);
  EXPECT_EQ(patchDocument(snapshot("x=-1\n"), {}, schema).status, SaveStatus::Invalid);
}

TEST_CASE(document_missing_is_distinct_from_unreadable_and_does_not_create) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("missing/config.toml");
  const auto missing = readDocument(path);
  EXPECT_TRUE(missing);
  EXPECT_FALSE(missing.value->revision.exists);
  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_FALSE(readDocument(directory.path()));
  const auto saved = saveDocument(path, {{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{1}}}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  struct stat metadata{};
  EXPECT_EQ(::stat(path.c_str(), &metadata), 0);
  EXPECT_EQ(metadata.st_mode & 0777, 0600);
}

TEST_CASE(document_saves_preserve_permissions_and_follow_symlinks) {
  TestSupport::TemporaryDirectory directory;
  const auto target = directory.child("target.toml");
  const auto link = directory.child("link.toml");
  write(target, "x=1\n");
  EXPECT_EQ(::chmod(target.c_str(), 0640), 0);
  std::filesystem::create_symlink(target, link);
  auto baseline = *readDocument(link).value;
  auto saved = saveDocument(link, {set(baseline, {"x"}, std::int64_t{2})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_TRUE(std::filesystem::is_symlink(link));
  EXPECT_EQ(readDocument(target).value->revision.bytes, "x=2\n");
  struct stat metadata{};
  EXPECT_EQ(::stat(target.c_str(), &metadata), 0);
  EXPECT_EQ(metadata.st_mode & 0777, 0640);
  std::filesystem::create_symlink(directory.child("absent.toml"), directory.child("dangling.toml"));
  EXPECT_FALSE(readDocument(directory.child("dangling.toml")));
}

TEST_CASE(document_cooperating_processes_merge_unrelated_edits) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("config.toml");
  write(path, "x=1\ny=1\n");
  const auto baseline = *readDocument(path).value;
  std::array<int, 2> gate{};
  EXPECT_EQ(::pipe(gate.data()), 0);
  const auto child = ::fork();
  EXPECT_TRUE(child >= 0);
  if (child == 0) {
    ::close(gate[1]);
    char signal = 0;
    if (::read(gate[0], &signal, 1) != 1) {
      ::_exit(2);
    }
    const auto saved = saveDocument(path, {set(baseline, {"x"}, std::int64_t{2})});
    ::_exit(saved.status == SaveStatus::Success ? 0 : 1);
  }
  ::close(gate[0]);
  EXPECT_EQ(::write(gate[1], "x", 1), 1);
  ::close(gate[1]);
  const auto saved = saveDocument(path, {set(baseline, {"y"}, std::int64_t{2})});
  int status = 0;
  EXPECT_EQ(::waitpid(child, &status, 0), child);
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 0);
  EXPECT_EQ(saved.status, SaveStatus::Success);
  const auto current = *readDocument(path).value;
  EXPECT_EQ(current.value({"x"}), std::optional<Value>{std::int64_t{2}});
  EXPECT_EQ(current.value({"y"}), std::optional<Value>{std::int64_t{2}});
}

TEST_CASE(appearance_v2_sparse_defaults_unknown_warnings_and_strict_known_values) {
  const auto decoded = decodeAppearanceDocument(snapshot("version=2\n[theme]\naccent='red'\nunknown=7\n"));
  EXPECT_TRUE(decoded);
  EXPECT_EQ(decoded.value->document_version, 2);
  EXPECT_EQ(decoded.value->appearance.version, 1);
  EXPECT_EQ(decoded.value->appearance.theme.accent, "red");
  EXPECT_EQ(decoded.value->appearance.typography, defaults().typography);
  EXPECT_EQ(decoded.diagnostics.size(), 1U);
  EXPECT_EQ(decoded.diagnostics.front().severity, Severity::Warning);
  EXPECT_FALSE(decodeAppearanceDocument(snapshot("version=2\n[typography]\nui_size=2\n")));
  EXPECT_FALSE(decodeAppearanceDocument(snapshot("version=2\n[theme]\naccent=7\n")));
  EXPECT_FALSE(decodeAppearanceDocument(snapshot("version=3\n")));
  EXPECT_FALSE(parse("version=2\n"));  // Explicit v1 API remains strict.
}

TEST_CASE(appearance_first_save_upgrade_and_reset_preserve_explicit_values) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  const std::string original = "# custom appearance\n" + *serialize(defaults()).value;
  write(path, original);
  const auto baseline = *readDocument(path).value;
  const auto saved = saveAppearanceDocument(path, {set(baseline, {"theme", "accent"}, std::string{"red"})});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  auto expected = original;
  expected.replace(expected.find("version = 1"), 11, "version = 2");
  expected.replace(expected.find("accent = \"blue\""), 15, "accent = 'red'");
  EXPECT_EQ(saved.snapshot->revision.bytes, expected);
  const auto reset = saveAppearanceDocument(
      path,
      {{.key = {"theme", "accent"}, .baseline = saved.snapshot->value({"theme", "accent"}), .pending = std::nullopt}});
  EXPECT_EQ(reset.status, SaveStatus::Success);
  EXPECT_EQ(readAppearanceDocument(path).value->appearance.theme.accent, "blue");
  EXPECT_EQ(readAppearanceDocument(path).value->appearance.typography, defaults().typography);
}

TEST_CASE(appearance_new_document_is_sparse_v2_and_unsupported_version_is_read_only) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  const auto saved = saveAppearanceDocument(
      path, {{.key = {"theme", "accent"}, .baseline = std::nullopt, .pending = Value{std::string{"red"}}}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->overrides.size(), 2U);
  EXPECT_EQ(readAppearanceDocument(path).value->document_version, 2);
  write(path, "version=99\n# preserve\n");
  EXPECT_EQ(saveAppearanceDocument(path, {}).status, SaveStatus::Invalid);
  EXPECT_EQ(readDocument(path).value->revision.bytes, "version=99\n# preserve\n");
}

TEST_CASE(document_detects_revision_changes_during_save) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("config.toml");
  write(path, "x=1\n");
  const auto baseline = *readDocument(path).value;
  int validations = 0;
  DocumentSchema schema;
  schema.validate_domain = [&](const DocumentSnapshot&) {
    if (++validations == 2) {
      write(path, "x=8 # external\n");
    }
    return std::vector<Diagnostic>{};
  };
  const auto saved = saveDocument(path, {set(baseline, {"x"}, std::int64_t{2})}, schema);
  EXPECT_EQ(saved.status, SaveStatus::RevisionChanged);
  EXPECT_EQ(readDocument(path).value->revision.bytes, "x=8 # external\n");
}

TEST_CASE(document_detects_symlink_retargeting_during_save) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("link.toml");
  const auto first = directory.child("first.toml");
  const auto second = directory.child("second.toml");
  write(first, "x=1\n");
  write(second, "x=9\n");
  std::filesystem::create_symlink(first, path);
  const auto baseline = *readDocument(path).value;
  int validations = 0;
  DocumentSchema schema;
  schema.validate_domain = [&](const DocumentSnapshot&) {
    if (++validations == 2) {
      std::filesystem::remove(path);
      std::filesystem::create_symlink(second, path);
    }
    return std::vector<Diagnostic>{};
  };
  const auto saved = saveDocument(path, {set(baseline, {"x"}, std::int64_t{2})}, schema);
  EXPECT_EQ(saved.status, SaveStatus::RevisionChanged);
  EXPECT_EQ(readDocument(first).value->revision.bytes, "x=1\n");
  EXPECT_EQ(readDocument(path).value->revision.bytes, "x=9\n");
}

TEST_CASE(document_reset_preserves_embedded_comments_but_not_string_hashes) {
  const auto baseline = snapshot("x=[\n 1, # keep inner\n '# string value',\n 2] # keep trailing\ny=3\n");
  const auto saved =
      patchDocument(baseline, {{.key = {"x"}, .baseline = baseline.value({"x"}), .pending = std::nullopt}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "# keep inner\n # keep trailing\ny=3\n");
}

TEST_CASE(document_unreadable_files_and_permission_failures_do_not_replace) {
  using namespace HoloNight::Config;
  if (::geteuid() == 0) {
    return;  // Real permission checks require an unprivileged process.
  }
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("config.toml");
  write(path, "x=1\n");
  EXPECT_EQ(::chmod(path.c_str(), 0000), 0);
  EXPECT_FALSE(readDocument(path));
  EXPECT_EQ(saveDocument(path, {{{"x"}, Value{std::int64_t{1}}, Value{std::int64_t{2}}}}).status,
            SaveStatus::StorageFailure);
  EXPECT_EQ(::chmod(path.c_str(), 0600), 0);
  EXPECT_EQ(::chmod(directory.path().c_str(), 0500), 0);
  const auto saved =
      saveDocument(path, {{.key = {"x"}, .baseline = Value{std::int64_t{1}}, .pending = Value{std::int64_t{2}}}});
  EXPECT_EQ(::chmod(directory.path().c_str(), 0700), 0);
  EXPECT_EQ(saved.status, SaveStatus::StorageFailure);
  EXPECT_EQ(readDocument(path).value->revision.bytes, "x=1\n");
}

TEST_CASE(appearance_legacy_load_accepts_v2_with_unchanged_effective_model_contract) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  write(path, "version=2\n[layout]\nscale=2\n");
  const auto loaded = load(path);
  EXPECT_TRUE(loaded);
  EXPECT_EQ(loaded.value->appearance.version, 1);
  EXPECT_EQ(loaded.value->appearance.layout.scale, 2.0);
  EXPECT_TRUE(saveAppearanceDocument(path, {{{"theme", "accent"}, std::nullopt, Value{std::string{"red"}}}}).status ==
              SaveStatus::Success);
}

TEST_CASE(document_guarded_rollback_restores_exact_bytes_and_refuses_external_changes) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  write(path, "version=2\n[theme] # heading\naccent = \"blue\" # note\n");
  const auto previous = *readDocument(path).value;
  const auto staged = saveAppearanceDocument(path, {set(previous, {"theme", "accent"}, std::string{"red"})});
  EXPECT_EQ(staged.status, SaveStatus::Success);
  EXPECT_EQ(restoreDocument(path, staged.snapshot->revision, previous, appearanceDocumentSchema()).status,
            SaveStatus::Success);
  EXPECT_EQ(readDocument(path).value->revision, previous.revision);
  const auto staged_again = saveAppearanceDocument(path, {set(previous, {"theme", "accent"}, std::string{"red"})});
  write(path, "version=2\n[theme]\naccent='green'\n");
  EXPECT_EQ(restoreDocument(path, staged_again.snapshot->revision, previous, appearanceDocumentSchema()).status,
            SaveStatus::RevisionChanged);
  EXPECT_EQ(readAppearanceDocument(path).value->appearance.theme.accent, "green");
}

TEST_CASE(document_guarded_rollback_restores_original_absence) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  const auto previous = *readDocument(path).value;
  const auto staged = saveAppearanceDocument(
      path, {{.key = {"theme", "accent"}, .baseline = std::nullopt, .pending = Value{std::string{"red"}}}});
  EXPECT_EQ(staged.status, SaveStatus::Success);
  EXPECT_EQ(restoreDocument(path, staged.snapshot->revision, previous, appearanceDocumentSchema()).status,
            SaveStatus::Success);
  EXPECT_FALSE(std::filesystem::exists(path));
}

TEST_CASE(appearance_save_classifies_unreadable_source_as_storage_failure) {
  const auto directory = std::filesystem::temp_directory_path();
  const auto result = saveAppearanceDocument(directory, {});
  EXPECT_EQ(result.status, SaveStatus::StorageFailure);
}

TEST_CASE(staged_rollback_preserves_unrelated_edits_merged_after_the_baseline_read) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("appearance.toml");
  write(path, "version=2\n[theme]\naccent='blue' # keep\n");
  const auto baseline = *readDocument(path).value;
  // Another writer adds unrelated content before our staged save acquires the lock.
  const std::string external = baseline.revision.bytes + "[future]\nvalue='external' # preserve\n";
  write(path, external);
  const auto staged = stageAppearanceDocument(path, {set(baseline, {"theme", "accent"}, std::string{"red"})});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_TRUE(staged.previous.has_value());
  EXPECT_EQ(staged.previous->revision.bytes, external);
  EXPECT_EQ(
      restoreDocument(path, staged.result.snapshot->revision, *staged.previous, appearanceDocumentSchema()).status,
      SaveStatus::Success);
  EXPECT_EQ(readDocument(path).value->revision.bytes, external);
}

TEST_CASE(staged_save_reports_no_previous_snapshot_on_failure_and_captures_absence) {
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("config.toml");
  const auto staged = stageDocument(path, {{.key = {"enabled"}, .baseline = std::nullopt, .pending = Value{true}}});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_TRUE(staged.previous.has_value());
  EXPECT_FALSE(staged.previous->revision.exists);
  const auto conflict = stageDocument(path, {{.key = {"enabled"}, .baseline = Value{false}, .pending = Value{false}}});
  EXPECT_EQ(conflict.result.status, SaveStatus::Conflict);
  EXPECT_FALSE(conflict.previous.has_value());
}

TEST_CASE(document_save_follows_existing_symlink_with_a_missing_target) {
  TestSupport::TemporaryDirectory directory;
  const auto target = directory.child("target.toml");
  const auto link = directory.child("link.toml");
  std::filesystem::create_symlink(target.filename(), link);
  const auto resolved = resolveDocumentTarget(link);
  EXPECT_TRUE(static_cast<bool>(resolved));
  EXPECT_EQ(*resolved.value, target);
  EXPECT_FALSE(std::filesystem::exists(target));
  const auto saved = saveDocument(link, {{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{1}}}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_TRUE(std::filesystem::is_symlink(link));
  EXPECT_TRUE(std::filesystem::exists(target));
}

TEST_CASE(document_save_follows_symlink_parent_with_a_missing_directory_target) {
  TestSupport::TemporaryDirectory directory;
  const auto target = directory.child("target-directory");
  const auto link = directory.child("linked-directory");
  std::filesystem::create_directory_symlink(target.filename(), link);
  const auto saved =
      saveDocument(link / "config.toml", {{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{1}}}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_TRUE(std::filesystem::is_symlink(link));
  EXPECT_TRUE(std::filesystem::exists(target / "config.toml"));
}

TEST_CASE(document_save_resolves_dot_dot_after_following_the_directory_link) {
  TestSupport::TemporaryDirectory directory;
  const auto target_directory = directory.child("physical/child");
  std::filesystem::create_directories(target_directory);
  const auto link = directory.child("logical");
  std::filesystem::create_directory_symlink(target_directory, link);
  const auto saved = saveDocument(link / ".." / "config.toml",
                                  {{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{1}}}});
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_TRUE(std::filesystem::exists(directory.child("physical/config.toml")));
  EXPECT_FALSE(std::filesystem::exists(directory.child("config.toml")));
}

TEST_CASE(document_save_rejects_symlink_loops_and_non_directory_traversal) {
  TestSupport::TemporaryDirectory directory;
  const auto link = directory.child("loop");
  std::filesystem::create_symlink(link.filename(), link);
  const auto edits = EditBatch{{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{1}}}};
  EXPECT_EQ(saveDocument(link, edits).status, SaveStatus::StorageFailure);
  EXPECT_TRUE(std::filesystem::is_symlink(link));
  const auto file = directory.child("file.toml");
  write(file, "x=1\n");
  EXPECT_EQ(saveDocument(file / ".." / "config.toml", edits).status, SaveStatus::StorageFailure);
  EXPECT_FALSE(std::filesystem::exists(directory.child("config.toml")));
  EXPECT_EQ(readDocument(file).value->revision.bytes, "x=1\n");
}

TEST_CASE(appearance_staging_creates_a_missing_symlink_target_without_replacing_the_link) {
  TestSupport::TemporaryDirectory directory;
  const auto target = directory.child("target.toml");
  const auto link = directory.child("appearance.toml");
  std::filesystem::create_symlink(target, link);
  const auto staged = stageAppearanceDocument(
      link, {{.key = {"theme", "accent"}, .baseline = std::nullopt, .pending = Value{std::string{"red"}}}});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_TRUE(staged.previous.has_value());
  EXPECT_FALSE(staged.previous->revision.exists);
  EXPECT_TRUE(std::filesystem::is_symlink(link));
  EXPECT_EQ(readAppearanceDocument(link).value->appearance.theme.accent, "red");
}

TEST_CASE(document_rollback_refuses_a_retargeted_symlink_even_with_identical_staged_bytes) {
  TestSupport::TemporaryDirectory directory;
  const auto first = directory.child("first.toml");
  const auto second = directory.child("second.toml");
  const auto link = directory.child("config.toml");
  write(first, "x=1\n");
  std::filesystem::create_symlink(first, link);
  const auto baseline = *readDocument(link).value;
  const auto staged = stageDocument(link, {set(baseline, {"x"}, std::int64_t{2})});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_TRUE(staged.previous.has_value());
  write(second, staged.result.snapshot->revision.bytes);
  std::filesystem::remove(link);
  std::filesystem::create_symlink(second, link);
  const auto restored = restoreDocument(link, staged.result.snapshot->revision, *staged.previous);
  EXPECT_EQ(restored.status, SaveStatus::RevisionChanged);
  EXPECT_EQ(readDocument(second).value->revision.bytes, staged.result.snapshot->revision.bytes);
  EXPECT_EQ(readDocument(first).value->revision.bytes, staged.result.snapshot->revision.bytes);
  EXPECT_EQ(std::filesystem::read_symlink(link), second);
}

TEST_CASE(document_rollback_restores_the_unchanged_physical_target_through_a_symlink) {
  TestSupport::TemporaryDirectory directory;
  const auto target = directory.child("target.toml");
  const auto link = directory.child("config.toml");
  write(target, "x=1 # keep\n");
  std::filesystem::create_symlink(target, link);
  const auto baseline = *readDocument(link).value;
  const auto staged = stageDocument(link, {set(baseline, {"x"}, std::int64_t{2})});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_EQ(staged.previous->path, target);
  const auto restored = restoreDocument(link, staged.result.snapshot->revision, *staged.previous);
  EXPECT_EQ(restored.status, SaveStatus::Success);
  EXPECT_EQ(readDocument(target).value->revision.bytes, "x=1 # keep\n");
  EXPECT_TRUE(std::filesystem::is_symlink(link));
}

TEST_CASE(document_rollback_of_original_absence_never_removes_a_new_symlink_target) {
  TestSupport::TemporaryDirectory directory;
  const auto first = directory.child("first.toml");
  const auto second = directory.child("second.toml");
  const auto link = directory.child("config.toml");
  std::filesystem::create_symlink(first, link);
  const auto staged =
      stageDocument(link, {{.key = {"x"}, .baseline = std::nullopt, .pending = Value{std::int64_t{2}}}});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_FALSE(staged.previous->revision.exists);
  write(second, staged.result.snapshot->revision.bytes);
  std::filesystem::remove(link);
  std::filesystem::create_symlink(second, link);
  EXPECT_EQ(restoreDocument(link, staged.result.snapshot->revision, *staged.previous).status,
            SaveStatus::RevisionChanged);
  EXPECT_EQ(readDocument(second).value->revision.bytes, staged.result.snapshot->revision.bytes);
  EXPECT_EQ(readDocument(first).value->revision.bytes, staged.result.snapshot->revision.bytes);
}

TEST_CASE(document_optionally_retains_comments_inside_replaced_arrays) {
  const auto baseline = snapshot("list = [\r\n'old#path', # first\r\n'other' # second\r\n] # outside\r\n");
  const EditBatch edits{set(baseline, {"list"}, AggregateValue{"[]"})};
  auto saved = patchDocument(baseline, edits, {}, ArrayComments::Keep);
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "list = [\r\n# first\r\n# second\r\n] # outside\r\n");
  saved = patchDocument(baseline, edits);
  EXPECT_EQ(saved.status, SaveStatus::Success);
  EXPECT_EQ(saved.snapshot->revision.bytes, "list = [] # outside\r\n");
}

TEST_CASE(document_table_rows_preserve_source_and_verify_changes) {
  const std::string first = "# one\r\n[[\"items\"]] # header\r\npath = '/a'\r\nname='A' # keep\r\n";
  const std::string second = "# two\r\n[[items]]\r\npath='/☾'\r\nnotes='''x\r\n[[items]]\r\ny'''\r\n";
  const std::string tail = "[other]\r\nx=42\r\n";
  auto doc = snapshot(first + second + tail);
  TableEdit edit{
      .key = {"items"},
      .baseline = doc,
      .rows = {{.source = 1}, {.source = 0, .fields = {{{"name"}, std::nullopt}, {{"path"}, std::string{"/b"}}}}},
  };
  auto patched = patchTables(doc, edit);
  EXPECT_EQ(patched.status, SaveStatus::Success);
  if (!patched.snapshot) {
    return;
  }
  EXPECT_EQ(patched.snapshot->revision.bytes,
            second + "# one\r\n[[\"items\"]] # header\r\npath = '/b'\r\n # keep\r\n" + tail);
  EXPECT_EQ(patchTables(*patched.snapshot, edit).status, SaveStatus::Success);
  edit.rows.clear();
  EXPECT_EQ(patchTables(*patched.snapshot, edit).status, SaveStatus::Conflict);
  edit.reviewed = patched.snapshot;
  EXPECT_EQ(patchTables(*patched.snapshot, edit).snapshot->revision.bytes, " # keep\r\n" + tail);
  edit.rows = {{.source = 7}};
  EXPECT_EQ(patchTables(doc, edit).status, SaveStatus::UnsupportedPatch);
}

TEST_CASE(document_table_creation_inline_and_locked_conflict) {
  DocumentSnapshot missing;
  TableEdit add{.key = {"items"}, .baseline = missing, .rows = {{.fields = {{{"path"}, std::string{"/a"}}}}}};
  auto created = patchTables(missing, add, {{.key = {"version"}, .baseline = {}, .pending = std::int64_t{1}}});
  EXPECT_EQ(created.status, SaveStatus::Success);
  if (!created.snapshot) {
    return;
  }
  EXPECT_EQ(created.snapshot->revision.bytes, "'version' = 1\n[[items]]\npath = '/a'\n");
  auto doc = snapshot("items = [{path='/☾', name='x'}, # keep\n { path='/b' },] # tail\n");
  TableEdit edit{
      .key = {"items"},
      .baseline = doc,
      .rows = {{.source = 1}, {.source = 0, .fields = {{{"name"}, std::nullopt}}}},
  };
  auto moved = patchTables(doc, edit);
  EXPECT_EQ(moved.status, SaveStatus::Success);
  if (!moved.snapshot) {
    return;
  }
  EXPECT_EQ(moved.snapshot->revision.bytes, "items = [ { path='/b' },{path='/☾'}, # keep\n] # tail\n");
  edit.rows.clear();
  auto empty = patchTables(doc, edit);
  EXPECT_EQ(empty.status, SaveStatus::Success);
  if (!empty.snapshot) {
    return;
  }
  add.baseline = *empty.snapshot;
  EXPECT_EQ(patchTables(*empty.snapshot, add).status, SaveStatus::Success);
  auto split = snapshot("[[items]]\na=1\n[other]\n[[items]]\na=2\n");
  edit.baseline = split;
  EXPECT_EQ(patchTables(split, edit).status, SaveStatus::UnsupportedPatch);
}

TEST_CASE(named_table_removal_preserves_comments_and_detects_concurrent_additions) {
  const KeyPath key{"calendar", "ics", "a.b"};
  const auto base = snapshot("[calendar.ics.'a.b'] # note\nurl='hidden' # keep\n[other]\nx=1\n");
  const NamedTableEdits edits{{.key = key, .baseline = namedFields(base, key), .remove = true}};
  auto saved = patchNamedTables(base, edits, {});
  EXPECT_TRUE(saved.snapshot);
  EXPECT_TRUE(saved.snapshot->revision.bytes == " # note\n # keep\n[other]\nx=1\n");
  const auto changed = snapshot("[calendar.ics.'a.b']\nurl='hidden'\nlabel='new'\n");
  EXPECT_TRUE(patchNamedTables(changed, edits, {}).status == SaveStatus::Conflict);
}

TEST_CASE(appearance_decoder_reports_invalid_snapshot_and_rejects_coercions) {
  auto doc = snapshot("version=2\n");
  doc.path = "bad.toml";
  doc.revision.bytes += "x=[";
  auto result = decodeAppearanceDocument(doc);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.diagnostics.front().code, ErrorCode::SyntaxError);
  EXPECT_EQ(result.diagnostics.front().path, doc.path);
  EXPECT_EQ(result.diagnostics.front().position->line, 2U);
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("type.toml");
  for (const auto* text : {
           "version=2.0",
           "version=2\ntypography.ui_size=12.0",
           "version=2\nshape.scale=true",
           "version=2\nshape.base_radius=false",
           "version=2\nlayout.scale=nan",
       }) {
    auto invalid = snapshot(text);
    EXPECT_FALSE(decodeAppearanceDocument(invalid));
    EXPECT_FALSE(validateDocument(invalid, appearanceDocumentSchema()).empty());
    write(path, text);
    EXPECT_EQ(saveAppearanceDocument(path, {}).status, SaveStatus::Invalid);
  }
  EXPECT_TRUE(decodeAppearanceDocument(snapshot("version=2\nshape.scale=1\nshape.base_radius=3")));
}

TEST_CASE(whole_inline_table_replacement_validates_structure) {
  const auto doc = snapshot("v={ x=1 } # keep\n");
  auto replace = [&](const char* literal) { return patchDocument(doc, {set(doc, {"v"}, AggregateValue{literal})}); };
  EXPECT_EQ(replace("{x=1}").snapshot->revision, doc.revision);
  for (const auto* literal : {"{}", "{x=3}", "{nested={y=2}}", "[{x=1},{y=2}]"}) {
    auto result = replace(literal);
    EXPECT_EQ(result.status, SaveStatus::Success);
    EXPECT_TRUE(result.snapshot->revision.bytes.ends_with(" # keep\n"));
    EXPECT_EQ(result.snapshot->value({"v"}), snapshot(std::string{"v="} + literal).value({"v"}));
  }
  for (const auto* literal : {"{}\nx=1", "{x=1}\n[injected]", "[]\n[[value]]"}) {
    EXPECT_EQ(replace(literal).status, SaveStatus::UnsupportedPatch);
  }
}

TEST_CASE(nan_comparisons_and_final_table_warnings) {
  const auto doc = snapshot("x=nan\n[n]\ny=nan\n[[rows]]\nz=nan\n");
  EXPECT_EQ(patchDocument(doc, {set(doc, {"x"}, Value{2})}).status, SaveStatus::Success);
  EXPECT_EQ(patchDocument(doc, {set(doc, {"x"}, *doc.value({"x"}))}).status, SaveStatus::Success);
  EXPECT_EQ(patchNamedTables(doc, {{{"n"}, namedFields(doc, {"n"}), true}}, {}).status, SaveStatus::Success);
  DocumentSchema schema;
  schema.validate_domain = [](const DocumentSnapshot& candidate) {
    Diagnostic note;
    note.severity = Severity::Warning;
    note.message = candidate.revision.bytes.find("new") != std::string::npos ? "after" : "before";
    return std::vector{note};
  };
  TableEdit edit{
      .key = {"rows"},
      .baseline = doc,
      .rows = {{.source = 0, .fields = {{{"new"}, Value{1}}}}},
      .reviewed = {},
  };
  const auto result = patchTables(doc, edit, {}, schema);
  EXPECT_EQ(result.status, SaveStatus::Success);
  EXPECT_EQ(result.diagnostics.front().message, "after");
}

TEST_CASE(bom_preservation_in_source_spans_and_insertions) {
  const std::string bom = "\xEF\xBB\xBF";
  const auto doc = snapshot(bom + "'é'=1 # ok\r\n[n]\r\nx=1\r\n");
  auto result = patchDocument(doc, {set(doc, {"é"}, Value{2})});
  EXPECT_EQ(result.status, SaveStatus::Success);
  EXPECT_EQ(result.snapshot->revision.bytes, bom + "'é'=2 # ok\r\n[n]\r\nx=1\r\n");
  result = patchDocument(doc, {{.key = {"é"}, .baseline = Value{1}, .pending = {}}});
  EXPECT_EQ(result.snapshot->revision.bytes, bom + " # ok\r\n[n]\r\nx=1\r\n");
  result = patchDocument(doc, {set(doc, {"a"}, Value{3})});
  EXPECT_TRUE(result.snapshot->revision.bytes.starts_with(bom + "'a' = 3\r\n"));
  result = patchDocument(snapshot(bom), {{.key = {"a"}, .baseline = {}, .pending = Value{3}}});
  EXPECT_EQ(result.snapshot->revision.bytes, bom + "'a' = 3\n");
  const auto named = snapshot(bom + "[n]\r\nx=1\r\n");
  result = patchNamedTables(named, {{.key = {"n"}, .baseline = namedFields(named, {"n"}), .remove = true}}, {});
  EXPECT_EQ(result.status, SaveStatus::Success);
  EXPECT_EQ(result.snapshot->revision.bytes, bom + "\r\n\r\n");
  const auto rows = snapshot(bom + "[[rows]]\r\nx='é'\r\n");
  result = patchTables(
      rows,
      {.key = {"rows"}, .baseline = rows, .rows = {{.source = 0, .fields = {{{"x"}, Value{1}}}}}, .reviewed = {}});
  EXPECT_EQ(result.snapshot->revision.bytes, bom + "[[rows]]\r\nx=1\r\n");
}

TEST_CASE(batch_insertion_skips_multiline_headers_and_groups_eof_edits) {
  auto doc = snapshot("note='''\n[a]\n'''\n['a.b']\nx=2\n[a]\n");
  auto result = patchDocument(doc, {
                                       {.key = {"a", "x"}, .baseline = {}, .pending = Value{1}},
                                       {.key = {"a.b", "y"}, .baseline = {}, .pending = Value{3}},
                                       {.key = {"z", "a"}, .baseline = {}, .pending = Value{4}},
                                   });
  EXPECT_EQ(result.status, SaveStatus::Success);
  EXPECT_EQ(result.snapshot->revision.bytes,
            "note='''\n[a]\n'''\n['a.b']\n'y' = 3\nx=2\n[a]\n'x' = 1\n['z']\n'a' = 4\n");
}

TEST_CASE(candidate_warnings_survive_named_and_staged_edits) {
  const auto doc = snapshot("version=2\n[extra]\na=1\n");
  const auto schema = appearanceDocumentSchema();
  const auto named = patchNamedTables(doc, {}, {set(doc, {"extra", "a"}, Value{2})}, schema);
  EXPECT_EQ(named.status, SaveStatus::Success);
  EXPECT_EQ(named.diagnostics.size(), 1U);
  EXPECT_EQ(named.diagnostics.front().severity, Severity::Warning);
  TestSupport::TemporaryDirectory directory;
  const auto path = directory.child("warnings.toml");
  write(path, doc.revision.bytes);
  const auto staged = stageAppearanceDocument(path, {set(doc, {"theme", "accent"}, std::string{"red"})});
  EXPECT_EQ(staged.result.status, SaveStatus::Success);
  EXPECT_EQ(staged.result.diagnostics.size(), 1U);
  EXPECT_EQ(staged.result.diagnostics.front().severity, Severity::Warning);
  EXPECT_EQ(staged.previous->revision, doc.revision);
}
