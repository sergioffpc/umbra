// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the base color of a material network: the one color that umbra shades a
// material's surfaces in (include/umbra/render/backend/material/base_color.h).
// A base color that is read wrongly gives the surface the wrong color. The
// tests check these properties:
//
// - The base color is the surface's color input times its weight input.
// - An input that the network does not give takes the default that the node's
//   nodedef declares.
// - The base color is the fallback material's 18% gray when the material has no
//   single color. That covers a connected input, an OSL shader, a node that
//   umbra does not read, and a network with no surface.

#include "umbra/render/backend/material/base_color.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/contract/prim/render_data.h"

namespace umbra::render::backend::material {
namespace {

const std::array<float, 3> kGray = kFallbackColor.rgb;

// A network of `nodes` whose surface is the output of the node at index
// `surface`.
contract::prim::MaterialNetwork NetworkOf(
    std::span<const contract::prim::MaterialNode> nodes,
    std::uint32_t surface) {
  return {
      .id = {},
      .path = "/Looks/Test",
      .nodes = nodes,
      .surface = {.node = contract::prim::NodeIndex(surface), .name = "out"},
  };
}

// A MaterialX node of the nodedef `shader`, with `parameters` and
// `connections`. The node's name is its shader.
contract::prim::MaterialNode NodeOf(
    std::string_view shader,
    std::span<const contract::prim::Parameter> parameters = {},
    std::span<const contract::prim::Connection> connections = {}) {
  return {
      .name = shader,
      .kind = contract::prim::ShaderKind::kMaterialX,
      .shader = shader,
      .parameters = parameters,
      .connections = connections,
  };
}

// The base color is the surface's color input. The case is a
// UsdPreviewSurface whose diffuseColor is red.
TEST(BaseColorTest, IsAPreviewSurfacesDiffuseColor) {
  const std::array parameters = {
      contract::prim::Parameter{
          .name = "diffuseColor",
          .value = base::colorimetry::Color{.rgb = {0.63F, 0.065F, 0.05F}},
      },
  };
  const std::array nodes = {
      NodeOf("ND_UsdPreviewSurface_surfaceshader", parameters),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb,
            (std::array{0.63F, 0.065F, 0.05F}));
}

// An input that the network does not give takes the nodedef's default. The
// case is a UsdPreviewSurface, of default 18% gray, and a glTF PBR surface,
// of default white.
TEST(BaseColorTest, TakesTheDefaultOfAnInputNotGiven) {
  const std::array nodes = {
      NodeOf("ND_UsdPreviewSurface_surfaceshader"),
      NodeOf("ND_gltf_pbr_surfaceshader"),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{1.0F, 1.0F, 1.0F}));
}

// The weight scales the color. The case is a standard surface of base_color
// (1, 0.5, 0) and base 0.5, then one with both inputs at their defaults.
TEST(BaseColorTest, ScalesAStandardSurfacesColorByItsWeight) {
  const std::array parameters = {
      contract::prim::Parameter{
          .name = "base_color",
          .value = base::colorimetry::Color{.rgb = {1.0F, 0.5F, 0.0F}},
      },
      contract::prim::Parameter{.name = "base", .value = 0.5F},
  };
  const std::array nodes = {
      NodeOf("ND_standard_surface_surfaceshader", parameters),
      NodeOf("ND_standard_surface_surfaceshader"),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb,
            (std::array{0.5F, 0.25F, 0.0F}));
  // The defaults are base_color 0.8 and base 1.
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{0.8F, 0.8F, 0.8F}));
}

// An ND_surface surface takes the base color of the BSDF that its bsdf
// input connects to.
TEST(BaseColorTest, FollowsASurfaceToItsBsdf) {
  // The network has the shape of the fallback material: an Oren-Nayar BSDF
  // behind ND_surface.
  const std::array parameters = {
      contract::prim::Parameter{
          .name = "color",
          .value = base::colorimetry::Color{.rgb = {0.2F, 0.4F, 0.6F}}},
  };
  const std::array connections = {
      contract::prim::Connection{.input = "bsdf",
                                 .node = contract::prim::NodeIndex(0),
                                 .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_oren_nayar_diffuse_bsdf", parameters),
      NodeOf("ND_surface", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb,
            (std::array{0.2F, 0.4F, 0.6F}));
}

// A connected color input has no single value, so the base color is gray.
TEST(BaseColorTest, IsGrayWhenTheColorIsConnected) {
  // The network has the shape of the displayColor material: a primvar reader
  // feeds the diffuse color.
  const std::array connections = {
      contract::prim::Connection{.input = "diffuseColor",
                                 .node = contract::prim::NodeIndex(0),
                                 .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_UsdPrimvarReader_vector3"),
      NodeOf("ND_UsdPreviewSurface_surfaceshader", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

// A connected weight input has no single value, so the base color is gray.
// The case is an image that feeds a standard surface's base.
TEST(BaseColorTest, IsGrayWhenTheWeightIsConnected) {
  const std::array connections = {
      contract::prim::Connection{.input = "base",
                                 .node = contract::prim::NodeIndex(0),
                                 .output = "out"},
  };
  const std::array nodes = {
      NodeOf("ND_image_float"),
      NodeOf("ND_standard_surface_surfaceshader", {}, connections),
  };
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

// A shader that umbra does not read gives gray. The case is an OSL shader,
// then a MaterialX node outside the table of shading nodes.
TEST(BaseColorTest, IsGrayForAShaderItDoesNotRead) {
  contract::prim::MaterialNode osl = NodeOf("/shaders/plastic.oso");
  osl.kind = contract::prim::ShaderKind::kOsl;
  const std::array nodes = {osl, NodeOf("ND_surface_unlit")};
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
}

// A network with no shading node gives gray.
TEST(BaseColorTest, IsGrayWithoutASurface) {
  const std::array nodes = {NodeOf("ND_surface")};
  // The first case names a surface past the last node. The second is an
  // ND_surface with no BSDF.
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 1)).rgb, kGray);
  EXPECT_EQ(BaseColorOf(NetworkOf(nodes, 0)).rgb, kGray);
}

}  // namespace
}  // namespace umbra::render::backend::material
