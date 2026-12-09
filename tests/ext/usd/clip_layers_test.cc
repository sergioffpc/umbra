// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the value-clip layers a stage names, include/umbra/ext/usd/stage.h
// (UsedLayersOf), and of the identity built on them,
// include/umbra/render/stage_identity.h. Each test writes a shot to a
// directory of its own: scene.usda, whose prim /World/D takes its size from
// value clips, and the clip files beside it.
//
// OpenUSD opens a clip's layer only when a clipped value is first resolved,
// so before that the stage's used layers hold none of them. The tests read
// the layers right after the stage opens, before any value, as a
// coordinator and a render node both do, and check that the clips and the
// manifest are there all the same.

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

#include "umbra/ext/usd/scene.h"
#include "umbra/ext/usd/stage.h"
#include "umbra/render/stage_identity.h"

// Defined when ThreadSanitizer instruments the build, as in
// tests/ext/usd/stage_test.cc.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_CLIP_LAYERS_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::ext::usd {
namespace {

namespace pxr = PXR_NS;

// A clip: the prim /Clip, whose size is sampled at `time`.
std::string ClipText(double time, double size) {
  return std::format(
      "#usda 1.0\n\ndef \"Clip\"\n{{\n    double size.timeSamples = "
      "{{ {}: {} }}\n}}\n",
      time, size);
}

// The manifest of the clips above: /Clip.size varies.
constexpr std::string_view kManifest =
    "#usda 1.0\n\nover \"Clip\"\n{\n    double size\n}\n";

// A clip set of two clips, clip_1.usda and clip_2.usda, active at time
// codes 1 and 2, with the manifest clip_manifest.usda.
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
// manifest: OpenUSD generates one, in memory.
constexpr std::string_view kTemplateClips = R"(
        dictionary default = {
            string primPath = "/Clip"
            string templateAssetPath = "./frame.#.usda"
            double templateEndTime = 2
            double templateStartTime = 1
            double templateStride = 1
        }
)";

class ClipLayersTest : public testing::Test {
 protected:
  void SetUp() override {
#ifdef UMBRA_CLIP_LAYERS_TEST_UNDER_TSAN
    // Before OpenUSD's first parallel work, which loads its plugins.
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

  // Writes scene.usda, /World/D with the clip set `clips`, and opens it.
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

// The identity of `layers` in this process; fails the test when there is
// none.
render::StageIdentity IdentityOf(const std::vector<UsedLayer>& layers) {
  std::vector<render::LayerSource> sources;
  for (const UsedLayer& layer : layers) {
    sources.push_back({.identifier = layer.identifier,
                       .file = layer.file,
                       .text = layer.text});
  }
  auto identity = render::IdentityOf(sources);
  EXPECT_TRUE(identity.has_value())
      << (identity ? "" : identity.error().message());
  return identity.value_or(render::StageIdentity{});
}

// Reads /World/D.size at time codes 1 and 2, which opens the clips.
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

TEST_F(ClipLayersTest, ListsTemplateClipsBeforeAnyValueIsRead) {
  WriteTemplateClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kTemplateClips);
  ASSERT_TRUE(stage);

  EXPECT_EQ(
      SortedIdentifiersOf(UsedLayersOf(*stage)),
      (std::vector<std::string>{PathOf("frame.1.usda"), PathOf("frame.2.usda"),
                                PathOf("scene.usda")}));
}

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

TEST_F(ClipLayersTest, ReadingATemplateClippedValueChangesNothing) {
  WriteTemplateClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kTemplateClips);
  ASSERT_TRUE(stage);

  const std::vector<std::string> before = IdentifiersOf(UsedLayersOf(*stage));
  ReadClippedValues(*stage);

  EXPECT_EQ(IdentifiersOf(UsedLayersOf(*stage)), before);
}

TEST_F(ClipLayersTest, AChangedClipFileGivesAnotherIdentityNamingIt) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);
  const render::StageIdentity coordinator = IdentityOf(UsedLayersOf(*stage));

  // The render node's copy of the second clip is another day's.
  Write("clip_2.usda", ClipText(2, 21));
  const render::StageIdentity render_node = IdentityOf(UsedLayersOf(*stage));

  const std::optional<std::string> difference =
      render::IdentityDifference(coordinator, render_node);
  ASSERT_TRUE(difference.has_value());
  EXPECT_NE(difference->find(PathOf("clip_2.usda")), std::string::npos)
      << *difference;
}

TEST_F(ClipLayersTest, AMissingClipFileGivesAnotherIdentityNamingIt) {
  WriteExplicitClips();
  const pxr::UsdStageRefPtr stage = OpenScene(kExplicitClips);
  ASSERT_TRUE(stage);
  const render::StageIdentity coordinator = IdentityOf(UsedLayersOf(*stage));

  // The render node has no copy of the second clip.
  std::filesystem::remove(directory_ / "clip_2.usda");
  const render::StageIdentity render_node = IdentityOf(UsedLayersOf(*stage));

  const std::optional<std::string> difference =
      render::IdentityDifference(coordinator, render_node);
  ASSERT_TRUE(difference.has_value());
  EXPECT_NE(difference->find("clip_2.usda"), std::string::npos) << *difference;
}

TEST_F(ClipLayersTest, AStageWithoutClipsListsTheLayersItUses) {
  Write("scene.usda", "#usda 1.0\n\ndef Xform \"World\"\n{\n}\n");
  auto stage = OpenStage(PathOf("scene.usda"));
  ASSERT_TRUE(stage.has_value());

  EXPECT_EQ(IdentifiersOf(UsedLayersOf(**stage)),
            (std::vector<std::string>{PathOf("scene.usda")}));
}

}  // namespace
}  // namespace umbra::ext::usd
