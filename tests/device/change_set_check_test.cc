// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the change set check (include/umbra/device/change_set_check.h),
// which the committer runs on each change set when the device component logs
// at debug. It is right when a change set whose ids do not apply to what the
// change sets before gave, or whose prims refer to one not held, fails with
// kInternal and names the prim at fault, and leaves the check holding what it
// held before; and when its digest of what it holds depends on the prims and
// their values alone, never on the ids the render delegate gave them, so that
// two commits of one stage can be compared whatever the order of their ids.

#include "umbra/device/change_set_check.h"

#include <Imath/ImathMatrix.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "faulty_change_sets.h"
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

namespace umbra::device {
namespace {

// One camera-to-world transform, the identity, aligned to kBufferAlignment
// as every numeric array of a change set must be.
struct alignas(kBufferAlignment) Transforms {
  std::array<Imath::M44d, 1> matrices{};
};

// The transforms every camera of these tests views.
const Transforms kTransforms;

// A camera at `path`, under `id`, of focal length `focal_length`, in meters.
Camera CameraAt(CameraId id, std::string_view path, double focal_length) {
  return {
      .id = id,
      .path = path,
      .camera_to_world = kTransforms.matrices,
      .focal_length = focal_length,
  };
}

// A change set that adds `cameras`, the camera ids counting `count`.
ChangeSet Adding(std::span<const Camera> cameras, std::uint32_t count) {
  ChangeSet changes;
  changes.ids.cameras = count;
  changes.cameras.added = cameras;
  return changes;
}

// The first two words of `message`, the kind and the id of the prim it names:
// "prototype 0".
std::string_view PrimNamed(std::string_view message) {
  return message.substr(0, message.find(' ', message.find(' ') + 1));
}

// Each faulty change set of tests/device/faulty_change_sets.h fails a fresh
// check with kInternal, naming the prim whose id does not apply: the ids of
// every kind are applied.
TEST(ChangeSetCheckTest, FailsAChangeSetWhoseIdsDoNotApply) {
  for (const testing::FaultyChangeSet& faulty : testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    ChangeSetCheck check;
    const auto checked = check.Check(faulty.changes);
    ASSERT_FALSE(checked.has_value());
    EXPECT_EQ(checked.error().code(), core::ErrorCode::kInternal);
    EXPECT_TRUE(
        checked.error().message().starts_with(PrimNamed(faulty.message)))
        << checked.error().message();
  }
}

// A material whose node reads a texture no change set added refers to a prim
// not held, which a device would read past its tables.
TEST(ChangeSetCheckTest, FailsAMaterialThatReadsATextureNotHeld) {
  const std::array<Parameter, 1> parameters = {
      Parameter{.name = "file", .value = TextureId{0}},
  };
  const std::array<MaterialNode, 1> nodes = {
      MaterialNode{
          .name = "image",
          .kind = ShaderKind::kMaterialX,
          .shader = "ND_image_color3",
          .parameters = parameters,
          .connections = {},
      },
  };
  const std::array<MaterialNetwork, 1> materials = {
      MaterialNetwork{
          .id = MaterialId{0},
          .path = "/Looks/wood",
          .nodes = nodes,
          .surface = {.node = 0, .name = "out"},
      },
  };
  ChangeSet changes;
  changes.ids.materials = 1;
  changes.ids.textures = 1;
  changes.materials.added = materials;
  ChangeSetCheck check;
  const auto checked = check.Check(changes);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), core::ErrorCode::kInternal);
  EXPECT_EQ(checked.error().message(),
            "material 0 (/Looks/wood), node image: texture 0 is not held");
}

// A change set that fails leaves the check holding what it held: its digest
// is unchanged, and a change set that applies to what it held then passes.
TEST(ChangeSetCheckTest, HoldsWhatItHeldBeforeAChangeSetThatFails) {
  ChangeSetCheck check;
  const std::array<Camera, 1> first = {CameraAt(CameraId{0}, "/cam", 0.05)};
  ASSERT_TRUE(check.Check(Adding(first, 1)).has_value());
  const std::uint64_t held = check.HeldDigest();
  // Camera 0 is held: adding it again does not apply.
  const std::array<Camera, 1> again = {CameraAt(CameraId{0}, "/other", 0.05)};
  ASSERT_FALSE(check.Check(Adding(again, 1)).has_value());
  EXPECT_EQ(check.HeldDigest(), held);
  ChangeSet update;
  update.ids.cameras = 1;
  const std::array<Camera, 1> updated = {CameraAt(CameraId{0}, "/cam", 0.035)};
  update.cameras.updated = updated;
  EXPECT_TRUE(check.Check(update).has_value());
  EXPECT_NE(check.HeldDigest(), held);
}

// Two checks given the same cameras under swapped ids hold the same prims
// with the same values, and digest them alike; a camera of another focal
// length digests apart.
TEST(ChangeSetCheckTest, DigestsThePrimsWhateverTheirIds) {
  const std::array<Camera, 2> ordered = {
      CameraAt(CameraId{0}, "/a", 0.05),
      CameraAt(CameraId{1}, "/b", 0.035),
  };
  const std::array<Camera, 2> swapped = {
      CameraAt(CameraId{1}, "/a", 0.05),
      CameraAt(CameraId{0}, "/b", 0.035),
  };
  const std::array<Camera, 2> refocused = {
      CameraAt(CameraId{0}, "/a", 0.05),
      CameraAt(CameraId{1}, "/b", 0.085),
  };
  ChangeSetCheck first;
  ChangeSetCheck second;
  ChangeSetCheck third;
  ASSERT_TRUE(first.Check(Adding(ordered, 2)).has_value());
  ASSERT_TRUE(second.Check(Adding(swapped, 2)).has_value());
  ASSERT_TRUE(third.Check(Adding(refocused, 2)).has_value());
  EXPECT_EQ(first.HeldDigest(), second.HeldDigest());
  EXPECT_NE(first.HeldDigest(), third.HeldDigest());
}

}  // namespace
}  // namespace umbra::device
