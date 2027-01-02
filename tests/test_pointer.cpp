// SPDX-License-Identifier: GPL-3.0-or-later
#include "holonight/config/pointer.h"
#include "holonight/config/test_support.h"
#include "test.h"
using namespace HoloNight::Config;
TEST_CASE(pointer_sparse_reset_and_conflicts) {
  TestSupport::TemporaryDirectory dir;
  auto path = dir.child("pointer.toml");
  auto empty = *readDocument(path).value;
  PointerProfile profile;
  PointerTarget id{"Track pad", 1, 2, true};
  profile[id].sway_identifier = "1:2:Track_pad";
  profile[id].properties = {
      {"tap", false}, {"pointerSpeed", -1.0}, {"scrollFactor", 3.0}, {"scrollMethod", std::string("edge")}};
  auto saved = stagePointer(empty, profile);
  EXPECT_EQ(saved.result.status, SaveStatus::Success);
  EXPECT_EQ(*decodePointer(*readDocument(path).value).value, profile);
  profile[id].properties["scrollFactor"] = 0.0;
  EXPECT_EQ(stagePointer(*saved.result.snapshot, profile).result.status, SaveStatus::Invalid);
  profile[id].properties["scrollFactor"] = 0.1;
  EXPECT_EQ(stagePointer(empty, profile).result.status, SaveStatus::Conflict);
  EXPECT_EQ(stagePointer(*saved.result.snapshot, {}).result.status, SaveStatus::Success);
  EXPECT_TRUE(decodePointer(*readDocument(path).value).value->empty());
}
TEST_CASE(pointer_rejects_malformed_or_duplicate_targets) {
  const std::string mouse = R"({name="Mouse",vendor=0,product=0,touchpad=false,shared=false,leftHanded=true})";
  auto valid = [](const std::string& text) {
    auto doc = parseDocument(text);
    return doc && decodePointer(*doc.value);
  };
  EXPECT_TRUE(valid("version=1\ndevices=[" + mouse + "]"));
  EXPECT_FALSE(valid("version=2\ndevices=[]"));
  EXPECT_FALSE(valid("version=1\ndevices=[" + mouse + "," + mouse + "]"));
  for (auto* field : {"tap=false", "pointerSpeed=1.1", "scrollFactor=nan", "accelProfile='custom'",
                      "swayIdentifier='*'", "unknown=true"}) {
    EXPECT_FALSE(valid("version=1\ndevices=[" + mouse.substr(0, mouse.size() - 1) + "," + field + "}]"));
  }
}
