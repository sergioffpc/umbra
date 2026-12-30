// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the value-clip layers that a stage names (UsedLayersOf,
// include/umbra/base/bridge/usd/stage.h). They also test the stage identity
// built on those layers
// (include/umbra/contract/stage_identity/stage_identity.h). Each test writes
// its files to a directory of its own. scene.usda holds the prim /World/D,
// which takes its size from value clips. The clip files lie beside it.
//
// OpenUSD opens a clip's layer only when it first resolves a clipped value.
// Before that, the stage's used layers hold no clip. The tests read the
// layers right after the stage opens, before any value, as a coordinator node
// and a render node both do. They check that the clips and the manifest are
// listed all the same.

#include <gtest/gtest.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/bridge/usd/stage.h"
#include "umbra/contract/stage_digest/stage_digest.h"
#include "umbra/contract/stage_identity/stage_identity.h"

// Defined when ThreadSanitizer instruments the build. OpenUSD's work then
// runs on one thread, as tests/base/bridge/usd/stage_test.cc explains.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_CLIP_LAYERS_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::base::bridge::usd {
namespace {

namespace pxr = PXR_NS;

// The text of a clip: the prim /Clip, whose size is `size` at the one time
// sample `time`.
std::string ClipText(double time, double size) {
  return std::format(
      "#usda 1.0\n\ndef \"Clip\"\n{{\n    double size.timeSamples = "
      "{{ {}: {} }}\n}}\n",
      time, size);
}

// The manifest of the clips that ClipText writes. It says that /Clip.size
// varies.
constexpr std::string_view kManifest =
    "#usda 1.0\n\nover \"Clip\"\n{\n    double size\n}\n";

// A clip set of two clips, clip_1.usda and clip_2.usda, active at time
// codes 1 and 2. Its manifest is clip_manifest.usda.
constexpr std::string_view kExplicitClips = R"(
        dictionary default = {
            double2[] active = [(1, 0), (2, 1)]
            asset[] assetPaths = [@./clip_1.usda@, @./clip_2.usda@]
            asset manifestAssetPath = @./clip_manifest.usda@
            string primPath = "/Clip"
            double2[] times = [(1, 1), (2, 2)]
        }
)";

// A clip set of template clips, frame.1.usda and frame.2.usda, with no
// manifest. OpenUSD generates a manifest in memory.
constexpr std::string_view kTemplateClips = R"(
        dictionary default = {
            string primPath = "/Clip"
            string templateAssetPath = "./frame.#.usda"
            double templateEndTime = 2
            double templateStartTime = 1
            double templateStride = 1
        }
)";

// Gives each test a temporary directory, and writes the scene and its clips
// there.
class ClipLayersTest : public testing::Test {
 protected:
  void SetUp() override {
#ifdef UMBRA_CLIP_LAYERS_TEST_UNDER_TSAN
    // The limit is set before OpenUSD's first parallel work, which loads
    // its plugins.
    static const bool kOneThread = [] {
      pxr::WorkSetConcurrencyLimit(1);
      return true;
    }();
    static_cast<void>(kOneThread);
#endif
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    directory_ = std::filesystem::temp_directory_path() /
                 std::format("umbra-clips-{}-{}", getpid(), info->name());
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override { std::filesystem::remove_all(directory_); }

  // The path of `name` in the test's directory.
  [[nodiscard]] std::string PathOf(std::string_view name) const {
    return (directory_ / name).string();
  }

  // Writes `text` to the file `name` of the test's directory.
  void Write(std::string_view name, std::string_view text) const {
    std::ofstream(directory_ / name) << text;
  }

  // Writes scene.usda, with /World/D under the clip set `clips`, and opens
  // its stage. Fails the test when the stage does not open.
  [[nodiscard]] pxr::UsdStageRefPtr OpenScene(std::string_view clips) const {
    Write("scene.usda",
          std::format("#usda 1.0\n\ndef Xform \"World\"\n{{\n"
                      "    def Cube \"D\" (\n        clips = {{{}        }}\n"
                      "    )\n    {{\n    }}\n}}\n",
                      clips));
    auto stage = OpenStage(PathOf("scene.usda"));
    EXPECT_TRUE(stage.has_value()) << (stage ? "" : stage.error().message());
    return stage.value_or(nullptr);
  }

  // Writes the clips of kExplicitClips, and their manifest.
  void WriteExplicitClips() const {
    Write("clip_1.usda", ClipText(1, 10));
    Write("clip_2.usda", ClipText(2, 20));
    Write("clip_manifest.usda", kManifest);
  }

  // Writes the clips of kTemplateClips.
  void WriteTemplateClips() const {
    Write("frame.1.usda", ClipText(1, 10));
    Write("frame.2.usda", ClipText(2, 20));
  }

  // The test's own directory, under the system's temporary directory. It is
  // named by the process id and the test's name, and removed at the end.
  std::filesystem::path directory_;
};

// The identifiers of `layers`, in their order.
std::vector<std::string> IdentifiersOf(const std::vector<UsedLayer>& layers) {
  std::vector<std::string> identifiers;
  identifiers.reserve(layers.size());
  for (const UsedLayer& layer : layers) {
    identifiers.push_back(layer.identifier);
  }
  return identifiers;
}

// The identifiers of `layers`, sorted.
std::vector<std::string> SortedIdentifiersOf(
    const std::vector<UsedLayer>& layers) {
  std::vector<std::string> identifiers = IdentifiersOf(layers);
  std::ranges::sort(identifiers);
  return identifiers;
}

// The stage identity of `layers` in this process. Fails the test when the
// identity cannot be built.
contract::stage_identity::StageIdentity IdentityOf(
    const std::vector<UsedLayer>& layers) {
  std::vector<contract::stage_identity::LayerSource> sources;
  for (const UsedLayer& layer : layers) {
    sources.push_back({.identifier = layer.identifier,
                       .file = layer.file,
                       .text = layer.text});
  }
  auto identity = contract::stage_digest::IdentityOf(sources);
  EXPECT_TRUE(identity.has_value())
      << (identity ? "" : identity.error().message());
  return identity.value_or(contract::stage_identity::StageIdentity{});
}

// Reads /World/D.size at time codes 1 and 2, which opens the clips. Checks
// the values the clips hold, 10 and 20.
void ReadClippedValues(const pxr::UsdStage& stage) {
  const pxr::UsdAttribute size =
      stage.GetAttributeAtPath(pxr::SdfPath("/World/D.size"));
  ASSERT_TRUE(size.IsValid());
  double value = 0.0;
  ASSERT_TRUE(size.Get(&value, pxr::UsdTimeCode(1.0)));
  EXPECT_EQ(value, 10.0);
  ASSERT_TRUE(size.Get(&value, pxr::UsdTimeCode(2.0)));
  EXPECT_EQ(value, 20.0);
}

// UsedLayersOf lists the clips and the manifest, each from its file, before
// OpenUSD opens them. An explicit clip set, read before any value, lists two
// clips, the manifest and the scene.
TEST_F(ClipLayersTest, ListsTheClipsAndTheManifestBeforeAnyValueIsRead) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);

  const std::vector<UsedLayer> layers = UsedLayersOf(*stage);

  EXPECT_EQ(SortedIdentifiersOf(layers),
            (std::vector<std::string>{
                PathOf("clip_1.usda"), PathOf("clip_2.usda"),
                PathOf("clip_manifest.usda"), PathOf("scene.usda")}));
  for (const UsedLayer& layer : layers) {
    EXPECT_EQ(layer.file, layer.identifier) << layer.identifier;
    EXPECT_TRUE(layer.text.empty()) << layer.identifier;
  }
}

// UsedLayersOf expands template clips before OpenUSD opens them. A template
// for frames 1 to 2 lists both frame files and the scene, and no manifest.
TEST_F(ClipLayersTest, ListsTemplateClipsBeforeAnyValueIsRead) {
  WriteTemplateClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kTemplateClips);
  ASSERT_TRUE(stage);

  EXPECT_EQ(
      SortedIdentifiersOf(UsedLayersOf(*stage)),
      (std::vector<std::string>{PathOf("frame.1.usda"), PathOf("frame.2.usda"),
                                PathOf("scene.usda")}));
}

// The list does not depend on which values the process has read. Reading
// both clipped values leaves the four layers of an explicit clip set as
// they are.
TEST_F(ClipLayersTest, ReadingAClippedValueChangesNothing) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);

  const std::vector<std::string> before = IdentifiersOf(UsedLayersOf(*stage));
  ReadClippedValues(*stage);
  const std::vector<std::string> after = IdentifiersOf(UsedLayersOf(*stage));

  EXPECT_EQ(after, before);
  EXPECT_EQ(after.size(), 4U);
}

// The list does not depend on which values the process has read, for
// template clips too. Reading both clipped values leaves the list as it
// is.
TEST_F(ClipLayersTest, ReadingATemplateClippedValueChangesNothing) {
  WriteTemplateClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kTemplateClips);
  ASSERT_TRUE(stage);

  const std::vector<std::string> before = IdentifiersOf(UsedLayersOf(*stage));
  ReadClippedValues(*stage);

  EXPECT_EQ(IdentifiersOf(UsedLayersOf(*stage)), before);
}

// A clip's content counts in the stage identity. When the second clip
// changes after the coordinator node's identity is taken, the identities
// differ, and the difference names that clip's path.
TEST_F(ClipLayersTest, AChangedClipFileGivesAnotherIdentityNamingIt) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);
  const contract::stage_identity::StageIdentity coordinator_node =
      IdentityOf(UsedLayersOf(*stage));

  // The render node's copy of the second clip holds another value.
  Write("clip_2.usda", ClipText(2, 21));
  const contract::stage_identity::StageIdentity render_node =
      IdentityOf(UsedLayersOf(*stage));

  const std::optional<std::string> difference =
      contract::stage_identity::IdentityDifference(coordinator_node,
                                                   render_node);
  ASSERT_TRUE(difference.has_value());
  EXPECT_NE(difference->find(PathOf("clip_2.usda")), std::string::npos)
      << *difference;
}

// A missing clip changes the stage identity. When the second clip's file
// is removed, the identities differ, and the difference names that clip.
TEST_F(ClipLayersTest, AMissingClipFileGivesAnotherIdentityNamingIt) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);
  const contract::stage_identity::StageIdentity coordinator_node =
      IdentityOf(UsedLayersOf(*stage));

  // The render node has no copy of the second clip.
  std::filesystem::remove(directory_ / "clip_2.usda");
  const contract::stage_identity::StageIdentity render_node =
      IdentityOf(UsedLayersOf(*stage));

  const std::optional<std::string> difference =
      contract::stage_identity::IdentityDifference(coordinator_node,
                                                   render_node);
  ASSERT_TRUE(difference.has_value());
  EXPECT_NE(difference->find("clip_2.usda"), std::string::npos) << *difference;
}

// A stage without clips lists only the layers it uses. A scene of one
// layer and no clips lists scene.usda alone.
TEST_F(ClipLayersTest, AStageWithoutClipsListsTheLayersItUses) {
  Write("scene.usda", "#usda 1.0\n\ndef Xform \"World\"\n{\n}\n");
  auto stage = OpenStage(PathOf("scene.usda"));
  ASSERT_TRUE(stage.has_value());

  EXPECT_EQ(IdentifiersOf(UsedLayersOf(**stage)),
            (std::vector<std::string>{PathOf("scene.usda")}));
}

}  // namespace
}  // namespace umbra::base::bridge::usd
