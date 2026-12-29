// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
#include "holonight/config/shortcuts.h"
#include "holonight/config/test_support.h"
#include "test.h"
using namespace HoloNight::Config;
TEST_CASE(shortcut_normalization_and_commands) {
  EXPECT_EQ(*normalizeShortcut("shift+Mod4+control+A").value, "Super+Ctrl+Shift+a");
  EXPECT_EQ(*normalizeShortcut("alt+Enter").value, "Alt+Return");
  EXPECT_EQ(*normalizeShortcut("XF86AudioMute").value, "XF86AudioMute");
  for (const auto* key : {"Meta+Super+x", "Ctrl+Shift_L", "Ctrl+", "A+B", "NoSuchKey", "Shift", "Ctrl+A,Ctrl+B"}) {
    EXPECT_FALSE(normalizeShortcut(key));
  }
  EXPECT_EQ(*parseShortcutCommand("sh -c 'echo a | cat' \"\"").value,
            (std::vector<std::string>{"sh", "-c", "echo a | cat", ""}));
  for (const auto* cmd : {"", "cat | cat", "test '", "a\\"}) {
    EXPECT_FALSE(parseShortcutCommand(cmd));
  }
}
TEST_CASE(shortcut_save_conflict_reset_and_rollback) {
  TestSupport::TemporaryDirectory dir;
  auto path = dir.child("shortcuts.toml");
  auto baseline = *readDocument(path).value;
  EXPECT_FALSE(decodeShortcuts(baseline).value->enabled);
  ShortcutProfile profile;
  profile.enabled = true;
  profile.bindings = {{"window.close", {}}, {"custom.test", {"Super+Return", "Ctrl+F3"}}, {"app.test", {"Alt+a"}}};
  profile.names["custom.test"] = "Example";
  profile.commands["custom.test"] = {"echo", "a \"quoted\" argument", ""};
  profile.applications["app.test"] = "test.desktop";
  profile.approved = {"Alt+a"};
  auto saved = stageShortcuts(baseline, profile);
  EXPECT_EQ(saved.result.status, SaveStatus::Success);
  EXPECT_EQ(*decodeShortcuts(*readDocument(path).value).value, profile);
  profile.bindings.erase("window.close");
  profile.bindings["app.terminal"] = {"Super+t", "Ctrl+Return"};
  EXPECT_EQ(stageShortcuts(baseline, profile).result.status, SaveStatus::Conflict);
  auto reset = stageShortcuts(*saved.result.snapshot, profile);
  EXPECT_EQ(reset.result.status, SaveStatus::Success);
  EXPECT_EQ(*decodeShortcuts(*readDocument(path).value).value, profile);
  EXPECT_EQ(restoreDocument(path, reset.result.snapshot->revision, *reset.previous).status, SaveStatus::Success);
  profile.bindings["window.close"] = {"Alt+A"};
  EXPECT_EQ(stageShortcuts(*saved.result.snapshot, profile).result.status, SaveStatus::Invalid);
  EXPECT_EQ(readDocument(path).value->revision, saved.result.snapshot->revision);
}
TEST_CASE(shortcut_rejects_malformed_documents_and_orphan_metadata) {
  for (const auto* row : {
           "false",
           "{id='custom.',name='Test',argv=['echo'],keys=[]}",
           "{id='custom.test',name='Test',argv=[],keys=[]}",
           "{id='app.test',desktop='../test.desktop',keys=[]}",
           "{id='window.close',keys=['Mod4+x','Super+X']}",
           "{id='window.close',keys=[false]}",
           "{id='app.terminal',desktop='test.desktop',keys=[]}",
       }) {
    auto doc = parseDocument(std::string("version=1\nenabled=true\napproved=[]\nactions=[") + row + "]\n");
    EXPECT_TRUE(doc);
    EXPECT_FALSE(decodeShortcuts(*doc.value));
  }
  TestSupport::TemporaryDirectory dir;
  auto doc = readDocument(dir.child("shortcuts.toml"));
  ShortcutProfile profile;
  profile.commands["custom.orphan"] = {"echo"};
  EXPECT_EQ(stageShortcuts(*doc.value, profile).result.status, SaveStatus::Invalid);
  EXPECT_FALSE(std::filesystem::exists(doc.value->path));
}
