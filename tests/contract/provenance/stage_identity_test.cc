// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the stage identity, by which a coordinator node tells whether a
// render node opened the same scene
// (include/umbra/contract/provenance/stage_identity.h). They check two things:
//
// - The digests are of the contents, wherever a content comes from. So the
//   same content always compares equal.
// - The comparison finds each kind of difference, and names it. It finds none
//   when only the order of the layers or the path of the config differs.
//
// The tests of the comparison write both identities by hand, with short made-up
// digests. The two differ in one thing only, so the text returned can come only
// from that.

#include "umbra/contract/provenance/stage_identity.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "umbra/base/core/error.h"

namespace umbra::contract::provenance {
namespace {

// A directory of the test's own. Its destructor removes it with everything
// in it.
class ScratchDirectory {
 public:
  // Creates the directory under the system's temporary directory. Its name
  // holds the process's ID and this object's address, so no two live
  // directories share it, even in tests that run at once.
  ScratchDirectory()
      : path_(std::filesystem::temp_directory_path() /
              std::format("umbra-stage-identity-{}-{}", ::getpid(),
                          reinterpret_cast<std::uintptr_t>(this))) {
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

  // See path_.
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  // The directory's absolute path.
  std::filesystem::path path_;
};

// A layer's digest depends only on its bytes, whether they come from a file or
// from the layer's text. Here a file and a text of the same bytes give the same
// 40 hexadecimal digits.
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

// Digesting fails when a layer's file cannot be read. Here the file is
// missing.
TEST(StageIdentityTest, DigestingALayerThatCannotBeReadFails) {
  const ScratchDirectory scratch;
  const std::string missing = (scratch.path() / "gone.usda").string();
  const std::array<LayerSource, 1> layers = {
      {{.identifier = missing, .file = missing, .text = {}}},
  };

  EXPECT_FALSE(DigestLayers(layers).has_value());
}

// The process always has a color configuration: a source to name it, and
// a SHA-1 of 40 hexadecimal digits.
TEST(StageIdentityTest, ThisProcessHasAColorConfiguration) {
  const auto config = ThisColorConfig();

  ASSERT_TRUE(config.has_value()) << config.error().message();
  EXPECT_FALSE(config->source.empty());
  EXPECT_EQ(config->sha1.size(), 40U);
}

// The identity that the tests of the comparison start from: a shot of two
// layers, the shot itself and a ball, under OpenColorIO's built-in config.
StageIdentity Shot() {
  return {
      .layers = {{.identifier = "/shots/a.usda", .sha1 = "aaaa"},
                 {.identifier = "/assets/ball.usda", .sha1 = "bbbb"}},
      .color_config = {.source = "ocio://cg-config-latest", .sha1 = "cccc"},
  };
}

// Two equal identities have no difference.
TEST(StageIdentityTest, TheSameIdentityDiffersInNothing) {
  EXPECT_EQ(IdentityDifference(Shot(), Shot()), std::nullopt);
}

// The order of the layers does not matter. Here the shot with its two layers
// swapped has no difference from the shot.
TEST(StageIdentityTest, TheOrderOfTheLayersDiffersInNothing) {
  StageIdentity reordered = Shot();
  std::swap(reordered.layers.at(0), reordered.layers.at(1));

  EXPECT_EQ(IdentityDifference(Shot(), reordered), std::nullopt);
}

// A layer that both sides have, with different digests, is named as the
// difference. Here the render node has another ball.
TEST(StageIdentityTest, NamesALayerOfAnotherDigest) {
  StageIdentity other = Shot();
  other.layers.at(1).sha1 = "dddd";

  EXPECT_EQ(IdentityDifference(Shot(), other),
            "another layers' digest: /assets/ball.usda differs");
}

// A layer that only one side has is named, whichever side has it. Here the
// render node first lacks the ball, and then has a cup that the coordinator
// node lacks.
TEST(StageIdentityTest, NamesALayerOnlyOneSideUsed) {
  StageIdentity fewer = Shot();
  fewer.layers.pop_back();
  StageIdentity more = Shot();
  more.layers.push_back({.identifier = "/assets/cup.usda", .sha1 = "eeee"});

  EXPECT_EQ(IdentityDifference(Shot(), fewer),
            "another layers' digest: /assets/ball.usda is missing");
  EXPECT_EQ(IdentityDifference(Shot(), more),
            "another layers' digest: /assets/cup.usda is not the "
            "coordinator node's");
}

// Two color configurations with different digests are a difference, and the
// text names where each was read from. Here the render node has a studio's
// config.
TEST(StageIdentityTest, NamesBothColorConfigurations) {
  StageIdentity other = Shot();
  other.color_config = {.source = "/studio/ocio/config.ocio", .sha1 = "ffff"};

  EXPECT_EQ(IdentityDifference(Shot(), other),
            "another $OCIO: the coordinator node's is ocio://cg-config-latest, "
            "the render node's /studio/ocio/config.ocio");
}

// A color configuration is compared by its digest, and not by where it was read
// from. Here the same config at another path is no difference.
TEST(StageIdentityTest, AConfigurationOfTheSameTextFromAnotherPathIsTheSame) {
  StageIdentity other = Shot();
  other.color_config.source = "/mnt/ocio/config.ocio";

  EXPECT_EQ(IdentityDifference(Shot(), other), std::nullopt);
}

}  // namespace
}  // namespace umbra::contract::provenance
