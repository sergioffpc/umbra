// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a stage's identity, include/umbra/render/stage_identity.h: the
// digest of its layers, read from their files or their text, and what a
// coordinator says differs when a render node's identity is not its own.
// The identities compared are built by hand, so that each difference is the
// only one.

#include "umbra/render/stage_identity.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "umbra/core/error.h"

namespace umbra::render {
namespace {

// A directory of the test's own, removed with everything in it.
class ScratchDirectory {
 public:
  ScratchDirectory()
      : path_(std::filesystem::temp_directory_path() /
              ("umbra-stage-identity-" +
               std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
    std::filesystem::create_directories(path_);
  }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;
  ScratchDirectory(ScratchDirectory&&) = delete;
  ScratchDirectory& operator=(ScratchDirectory&&) = delete;
  ~ScratchDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

TEST(StageIdentityTest, DigestsALayerByItsFileOrItsText) {
  const ScratchDirectory scratch;
  const std::filesystem::path file = scratch.path() / "shot.usda";
  std::ofstream(file) << "#usda 1.0\n";
  const std::array<LayerSource, 2> layers = {{
      {.identifier = file.string(), .file = file.string(), .text = {}},
      {.identifier = "anon:session", .file = {}, .text = "#usda 1.0\n"},
  }};

  const auto digests = DigestLayers(layers);

  ASSERT_TRUE(digests.has_value()) << digests.error().message();
  ASSERT_EQ(digests->size(), 2U);
  EXPECT_EQ(digests->at(0).identifier, file.string());
  EXPECT_EQ(digests->at(1).identifier, "anon:session");
  // The same bytes, whether read from the file or held as text.
  EXPECT_EQ(digests->at(0).sha1, digests->at(1).sha1);
  EXPECT_EQ(digests->at(0).sha1.size(), 40U);
}

TEST(StageIdentityTest, DigestingALayerThatCannotBeReadFails) {
  const ScratchDirectory scratch;
  const std::string missing = (scratch.path() / "gone.usda").string();
  const std::array<LayerSource, 1> layers = {
      {{.identifier = missing, .file = missing, .text = {}}},
  };

  EXPECT_FALSE(DigestLayers(layers).has_value());
}

TEST(StageIdentityTest, ThisProcessHasAColorConfiguration) {
  const auto config = ThisColorConfig();

  ASSERT_TRUE(config.has_value()) << config.error().message();
  EXPECT_FALSE(config->source.empty());
  EXPECT_EQ(config->sha1.size(), 40U);
}

// The identity of a shot of two layers, under the built-in config.
StageIdentity Shot() {
  return {
      .layers = {{.identifier = "/shots/a.usda", .sha1 = "aaaa"},
                 {.identifier = "/assets/ball.usda", .sha1 = "bbbb"}},
      .color_config = {.source = "ocio://cg-config-latest", .sha1 = "cccc"},
  };
}

TEST(StageIdentityTest, TheSameIdentityDiffersInNothing) {
  EXPECT_EQ(IdentityDifference(Shot(), Shot()), std::nullopt);
}

TEST(StageIdentityTest, TheOrderOfTheLayersDiffersInNothing) {
  StageIdentity reordered = Shot();
  std::swap(reordered.layers.at(0), reordered.layers.at(1));

  EXPECT_EQ(IdentityDifference(Shot(), reordered), std::nullopt);
}

TEST(StageIdentityTest, NamesALayerOfAnotherDigest) {
  StageIdentity other = Shot();
  other.layers.at(1).sha1 = "dddd";

  EXPECT_EQ(IdentityDifference(Shot(), other),
            "another layers' digest: /assets/ball.usda differs");
}

TEST(StageIdentityTest, NamesALayerOnlyOneSideUsed) {
  StageIdentity fewer = Shot();
  fewer.layers.pop_back();
  StageIdentity more = Shot();
  more.layers.push_back({.identifier = "/assets/cup.usda", .sha1 = "eeee"});

  EXPECT_EQ(IdentityDifference(Shot(), fewer),
            "another layers' digest: /assets/ball.usda is missing");
  EXPECT_EQ(IdentityDifference(Shot(), more),
            "another layers' digest: /assets/cup.usda is not the "
            "coordinator's");
}

TEST(StageIdentityTest, NamesBothColorConfigurations) {
  StageIdentity other = Shot();
  other.color_config = {.source = "/studio/ocio/config.ocio", .sha1 = "ffff"};

  EXPECT_EQ(IdentityDifference(Shot(), other),
            "another $OCIO: the coordinator's is ocio://cg-config-latest, "
            "the render node's /studio/ocio/config.ocio");
}

TEST(StageIdentityTest, AConfigurationOfTheSameTextFromAnotherPathIsTheSame) {
  StageIdentity other = Shot();
  other.color_config.source = "/mnt/ocio/config.ocio";

  EXPECT_EQ(IdentityDifference(Shot(), other), std::nullopt);
}

}  // namespace
}  // namespace umbra::render
