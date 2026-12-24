// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A material network, as a device receives it: what a surface is made of, as
// small calculations, the nodes, that feed one another.
// include/umbra/render/frontend/delegate/material.h explains materials,
// networks, and the two systems that nodes come from, MaterialX and OSL.
//
// What stands between the host and the devices here is a description, and no
// program. The host does not compile the material, and nothing in the view
// depends on the kind of device
// (docs/adr/0008-materials-cross-as-neutral-networks.md).
//
// How a network is held. The nodes are one array, and a node names another by
// its position in it. Each node holds two lists. Its parameters are the inputs
// that hold a value. Its connections are the inputs that take the output of
// another node. For example, a matte wall with an image on it:
//
//   position   shader                       its inputs
//   0          ND_image_color3              file = texture 4
//   1          ND_oren_nayar_diffuse_bsdf   color ← "out" of node 0
//   2          ND_surface                   bsdf  ← "out" of node 1
//
//   surface = "out" of node 2
//
// The network's `surface` says where to begin. From there, the connections lead
// back to every node that the surface depends on. An input in neither list has
// the default that the shader declares.
//
// What the devices use. No device runs the network. Each reads one base color
// from it, for the whole surface
// (include/umbra/render/backend/material/base_color.h).
//
// The colors follow the conventions of
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// The value of a parameter. The type held says what it is:
//
// - a vector or a point of N components is a std::array of N;
// - a 3 × 3 or 4 × 4 matrix is an array of 9 or 16, row after row;
// - a color is a Color or a ColorAlpha, in ACEScg, and never a plain array;
// - an image file is the id of its texture;
// - an array of numbers or of texts is a span.
using ParameterValue =
    std::variant<bool, std::int32_t, float, std::array<float, 2>,
                 std::array<float, 3>, std::array<float, 4>,
                 std::array<float, 9>, std::array<float, 16>,
                 base::colorimetry::Color, base::colorimetry::ColorAlpha,
                 std::string_view, TextureId, std::span<const std::int32_t>,
                 std::span<const float>, std::span<const std::string_view>>;

// The value a node gives one of its inputs.
struct Parameter {
  // The input's name, as its shader declares it ("base_color").
  std::string_view name;
  // Its value, of the input's type.
  ParameterValue value;
};

// The members of a parameter, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Parameter& parameter) {
  const auto& [name, value] = parameter;
  return std::tie(name, value);
}

// Is the tag of the nodes of a material network.
struct Node {
  using Rep = std::uint32_t;
};

// A node's position in MaterialNetwork::nodes.
using NodeIndex = base::quantity::Index<Node>;

// An input of a node connected to the output of another node.
struct Connection {
  // The input it feeds.
  std::string_view input;
  // The node it comes from.
  NodeIndex node;
  // The output of that node ("out", "rgb").
  std::string_view output;
};

// The members of a connection, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Connection& connection) {
  const auto& [input, node, output] = connection;
  return std::tie(input, node, output);
}

// Which system the shader of a node comes from.
enum class ShaderKind : std::uint8_t {
  // MaterialX. The nodes of USD's UsdPreviewSurface have MaterialX shaders too.
  kMaterialX,
  // OSL, the Open Shading Language, as a compiled shader.
  kOsl,
};

// A node of a material network.
struct MaterialNode {
  // Its name within the network, unique ("Texture").
  std::string_view name;
  // Whether `shader` names a MaterialX nodedef or an OSL shader.
  ShaderKind kind = ShaderKind::kMaterialX;
  // For MaterialX, the id of the nodedef, which declares the shader
  // ("ND_standard_surface_surfaceshader"). For OSL, the absolute path of the
  // compiled shader, an .oso file.
  std::string_view shader;
  // The inputs that hold a value.
  std::span<const Parameter> parameters;
  // The inputs that take the output of another node.
  std::span<const Connection> connections;
};

// The members of a node, in order (see include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const MaterialNode& node) {
  const auto& [name, kind, shader, parameters, connections] = node;
  return std::tie(name, kind, shader, parameters, connections);
}

// The output of a node.
struct NodeOutput {
  // The node whose output it is.
  NodeIndex node;
  // Its name ("out", "surface").
  std::string_view name;
};

// The members of a node's output, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const NodeOutput& output) {
  const auto& [node, name] = output;
  return std::tie(node, name);
}

// A material, as a network of nodes (see the top of this file).
struct MaterialNetwork {
  // Its id among the materials.
  MaterialId id{};
  // The path of its prim ("/World/Looks/Car"). A material that umbra makes
  // itself has a name instead ("fallback").
  std::string_view path;
  // Its nodes. A NodeIndex is a position here.
  std::span<const MaterialNode> nodes;
  // The output that says what the surface does with light.
  NodeOutput surface;
};

// The members of a material, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const MaterialNetwork& material) {
  const auto& [id, path, nodes, surface] = material;
  return std::tie(id, path, nodes, surface);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
