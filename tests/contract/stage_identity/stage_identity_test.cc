// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the comparison of two stage identities, by which a coordinator node
// tells whether a render node opened the same scene
// (include/umbra/contract/stage_identity/stage_identity.h). The comparison
// finds each kind of difference, and names it. It finds none when only the
// order of the layers or the path of the config differs.
//
// The tests write both identities by hand, with short made-up digests. The two
// differ in one thing only, so the text returned can come only from that.

#include "umbra/contract/stage_identity/stage_identity.h"

#include <gtest/gtest.h>

#include <optional>
#include <utility>

namespace umbra::contract::stage_identity {
namespace {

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
}  // namespace umbra::contract::stage_identity
