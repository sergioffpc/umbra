// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the base color a CPU device gives what a ray meets (see
// include/umbra/device/cpu/cpu_device.h). It is right when a hit on a
// prototype's triangle names the material of that triangle, and the device
// gives the base color the commit resolved for that material; when a
// later commit that changes only the material changes the color; and when
// a prototype with no material shows the fallback material's gray.

#include "umbra/device/cpu/cpu_device.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <embree4/rtcore_device.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include "umbra/core/error.h"
#include "umbra/device/base_color.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/embree/errors.h"

namespace umbra::device::cpu {
namespace {

// One triangle at z = -1, facing +Z, across the -Z axis.
constexpr std::array kPoints = {
    Float3{.value = {-1.0F, -1.0F, -1.0F}, .padding = 0.0F},
    Float3{.value = {1.0F, -1.0F, -1.0F}, .padding = 0.0F},
    Float3{.value = {0.0F, 1.0F, -1.0F}, .padding = 0.0F},
};
constexpr std::array<Triangle, 1> kTriangles = {Triangle{0, 1, 2}};
const std::array<std::span<const Float3>, 1> kPointSamples = {kPoints};
const std::array<Imath::M44d, 1> kIdentity = {Imath::M44d()};
const std::array kInstances = {
    Instance{.object_to_world = kIdentity, .primvars = {}},
};
constexpr std::array kSourceFaces = {std::uint32_t{0}};
constexpr std::array kFaceVertexCounts = {std::uint32_t{3}};

// The triangle as prototype 0, of `materials`.
Prototype TriangleOf(std::span<const MaterialId> materials) {
  Prototype prototype;
  prototype.path = "/Triangle";
  prototype.points = kPointSamples;
  prototype.triangles = kTriangles;
  prototype.source_faces = kSourceFaces;
  prototype.face_vertex_counts = kFaceVertexCounts;
  prototype.materials = materials;
  prototype.instances = kInstances;
  return prototype;
}

// A UsdPreviewSurface of diffuse color `rgb`, as material 0.
struct PreviewSurface {
  explicit PreviewSurface(std::array<float, 3> rgb)
      : parameters{
            Parameter{
                .name = "diffuseColor",
                .value = Color{.rgb = rgb},
            },
        },
        nodes{
            MaterialNode{
                .name = "surface",
                .kind = ShaderKind::kMaterialX,
                .shader = "ND_UsdPreviewSurface_surfaceshader",
                .parameters = parameters,
                .connections = {},
            },
        },
        network{
            MaterialNetwork{
                .id = MaterialId{0},
                .path = "/Looks/Surface",
                .nodes = nodes,
                .surface = {.node = 0, .name = "out"},
            },
        } {}

  std::array<Parameter, 1> parameters;
  std::array<MaterialNode, 1> nodes;
  std::array<MaterialNetwork, 1> network;
};

// A ray from the origin down -Z, which meets the triangle at 1 m.
constexpr Ray kDown{
    .origin = Imath::V3f(0.0F),
    .direction = Imath::V3f(0.0F, 0.0F, -1.0F),
    .time = 0.0F,
    .t_min = 0.0F,
    .t_max = 10.0F,
};

class CpuDeviceTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(ext::embree::Initialize().has_value());
  }

  CpuDevice device_{0};
};

TEST_F(CpuDeviceTest, GivesAHitTheBaseColorOfItsMaterial) {
  const PreviewSurface red({0.63F, 0.065F, 0.05F});
  const std::array materials = {MaterialId{0}};
  const std::array prototypes = {TriangleOf(materials)};
  ChangeSet changes;
  changes.ids = {.prototypes = 1, .materials = 1};
  changes.prototypes.added = prototypes;
  changes.materials.added = red.network;
  ASSERT_TRUE(device_.Commit(changes).has_value());

  const std::optional<Hit> hit = device_.Intersect(kDown);
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(hit.value_or(Hit{}).kind, HitKind::kPrototype);
  EXPECT_EQ(hit.value_or(Hit{}).material, MaterialId{0});
  EXPECT_EQ(device_.BaseColorOf(hit.value_or(Hit{})),
            Imath::V3f(0.63F, 0.065F, 0.05F));

  // A commit that updates the material alone recolors the hit.
  const PreviewSurface green({0.14F, 0.45F, 0.091F});
  ChangeSet recolor;
  recolor.ids = changes.ids;
  recolor.materials.updated = green.network;
  ASSERT_TRUE(device_.Commit(recolor).has_value());
  const std::optional<Hit> again = device_.Intersect(kDown);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(device_.BaseColorOf(again.value_or(Hit{})),
            Imath::V3f(0.14F, 0.45F, 0.091F));
}

TEST_F(CpuDeviceTest, GivesAPrototypeWithoutMaterialTheFallbacksGray) {
  const std::array prototypes = {TriangleOf({})};
  ChangeSet changes;
  changes.ids = {.prototypes = 1};
  changes.prototypes.added = prototypes;
  ASSERT_TRUE(device_.Commit(changes).has_value());

  const std::optional<Hit> hit = device_.Intersect(kDown);
  ASSERT_TRUE(hit.has_value());
  EXPECT_FALSE(hit.value_or(Hit{}).material.has_value());
  EXPECT_EQ(device_.BaseColorOf(hit.value_or(Hit{})),
            Imath::V3f(kFallbackBaseColor));
}

// Embree out of memory is kResourceExhausted, which has the device sit out
// the rest of the run; any other failure of a build is kUnavailable, which
// stops the render.
TEST(EmbreeBuildErrorTest, OutOfMemoryIsResourceExhausted) {
  EXPECT_EQ(ext::embree::BuildError(RTC_ERROR_OUT_OF_MEMORY, "a light").code(),
            core::ErrorCode::kResourceExhausted);
  EXPECT_EQ(
      ext::embree::BuildError(RTC_ERROR_INVALID_OPERATION, "a light").code(),
      core::ErrorCode::kUnavailable);
}

}  // namespace
}  // namespace umbra::device::cpu
