// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the base color of a material network (see
// include/umbra/material/base_color.h). The base color is right when it is
// the surface's color input times its weight, the nodedef's default for an
// input the network does not give, and the fallback material's 18% gray
// whenever it has no single value: a connected input, an OSL shader, a
// node umbra does not read, a network with no surface.

#include "umbra/material/base_color.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/device/render_data.h"

namespace umbra::material {
namespace {

const std::array<float, 3> kGray = kFallbackColor.rgb;

// A network of `nodes` whose surface is the output of node `surface`.
device::MaterialNetwork NetworkOf(std::span<const device::MaterialNode> nodes,
                                  std::uint32_t surface) {
  return {
      .id = {},
      .path = "/Looks/Test",
      .nodes = nodes,
      .surface = {.node = surface, .name = "out"},
  };
}

// A MaterialX node of `shader`, with `parameters` and `connections`.
device::MaterialNode NodeOf(
    std::string_view shader, std::span<const device::Parameter> parameters = {},
    std::span<const device::Connection> connections = {}) {
  return {
      .name = shader,
      .kind = device::ShaderKind::kMaterialX,
      .shader = shader,
      .parameters = parameters,
      .connections = connections,
  };
}

TEST(BaseColorTest, IsAPreviewSurfacesDiffuseColor) {
  const std::array parameters = {
      device::Parameter{
          .name = "diffuseColor",
          .value = device::Color{.rgb = {0.63F, 0.065F, 0.05F}},
      },
  };
  const std::array nodes = {
      NodeOf("ND_UsdPreviewSurface_surfaceshader", parameters),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb,
            (std::array{0.63F, 0.065F, 0.05F}));
}

TEST(BaseColorTest, TakesTheDefaultOfAnInputNotGiven) {
  const std::array nodes = {
      NodeOf("ND_UsdPreviewSurface_surfaceshader"),
      NodeOf("ND_gltf_pbr_surfaceshader"),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{1.0F, 1.0F, 1.0F}));
}

TEST(BaseColorTest, ScalesAStandardSurfacesColorByItsWeight) {
  const std::array parameters = {
      device::Parameter{
          .name = "base_color",
          .value = device::Color{.rgb = {1.0F, 0.5F, 0.0F}},
      },
      device::Parameter{.name = "base", .value = 0.5F},
  };
  const std::array nodes = {
      NodeOf("ND_standard_surface_surfaceshader", parameters),
      NodeOf("ND_standard_surface_surfaceshader"),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb,
            (std::array{0.5F, 0.25F, 0.0F}));
  // base_color 0.8 and base 1.
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{0.8F, 0.8F, 0.8F}));
}

TEST(BaseColorTest, FollowsASurfaceToItsBsdf) {
  // The fallback material: an Oren-Nayar BSDF behind ND_surface.
  const std::array parameters = {
      device::Parameter{.name = "color",
                        .value = device::Color{.rgb = {0.2F, 0.4F, 0.6F}}},
  };
  const std::array connections = {
      device::Connection{.input = "bsdf", .node = 0, .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_oren_nayar_diffuse_bsdf", parameters),
      NodeOf("ND_surface", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{0.2F, 0.4F, 0.6F}));
}

TEST(BaseColorTest, IsGrayWhenTheColorIsConnected) {
  // The displayColor material: a primvar reader feeds the diffuse color.
  const std::array connections = {
      device::Connection{.input = "diffuseColor", .node = 0, .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_UsdPrimvarReader_vector3"),
      NodeOf("ND_UsdPreviewSurface_surfaceshader", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

TEST(BaseColorTest, IsGrayWhenTheWeightIsConnected) {
  const std::array connections = {
      device::Connection{.input = "base", .node = 0, .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_image_float"),
      NodeOf("ND_standard_surface_surfaceshader", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

TEST(BaseColorTest, IsGrayForAShaderItDoesNotRead) {
  device::MaterialNode osl = NodeOf("/shaders/plastic.oso");
  osl.kind = device::ShaderKind::kOsl;
  const std::array nodes = {osl, NodeOf("ND_surface_unlit")};
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

TEST(BaseColorTest, IsGrayWithoutASurface) {
  const std::array nodes = {NodeOf("ND_surface")};
  // A surface past the nodes, and an ND_surface with no BSDF.
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
}

}  // namespace
}  // namespace umbra::material
