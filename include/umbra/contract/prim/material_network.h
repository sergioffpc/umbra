// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A material network: a material as nodes with their parameters and
// connections, and no shader code.
//
// Read in the units and conventions of render data: see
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

// The value of a parameter. A vector or a point of N components is a
// std::array of N. A 3 × 3 or 4 × 4 matrix is an array of 9 or 16,
// row-major.
using ParameterValue =
    std::variant<bool, std::int32_t, float, std::array<float, 2>,
                 std::array<float, 3>, std::array<float, 4>,
                 std::array<float, 9>, std::array<float, 16>,
                 base::colorimetry::Color, base::colorimetry::ColorAlpha,
                 std::string_view, TextureId, std::span<const std::int32_t>,
                 std::span<const float>, std::span<const std::string_view>>;

// The value a node gives one of its inputs.
struct Parameter {
  // The input's name, as its nodedef or shader declares it ("base_color").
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

// Is the tag of a material network's nodes, in the order of
// MaterialNetwork::nodes.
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

// What a node of a material network runs.
enum class ShaderKind : std::uint8_t {
  // A MaterialX nodedef, UsdPreviewSurface's among them.
  kMaterialX,
  // A compiled OSL shader.
  kOsl,
};

// A node of a material network.
struct MaterialNode {
  // Its name within the network, unique ("Texture").
  std::string_view name;
  // Whether `shader` names a MaterialX nodedef or an OSL shader.
  ShaderKind kind = ShaderKind::kMaterialX;
  // The MaterialX nodedef id ("ND_standard_surface_surfaceshader"), or the
  // absolute path of the .oso shader.
  std::string_view shader;
  // The values of its inputs that are not connected. An input with no value
  // here takes its default.
  std::span<const Parameter> parameters;
  // Its connected inputs.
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

// A material, as a network of nodes, with no shader code
// (docs/adr/0008-materials-cross-as-neutral-networks.md).
struct MaterialNetwork {
  // Its id among the materials.
  MaterialId id{};
  // The path of its prim ("/World/Looks/Car"), or the name of a material of
  // umbra's ("fallback").
  std::string_view path;
  // Its nodes, which Connection and NodeOutput refer to by index.
  std::span<const MaterialNode> nodes;
  // The output its surface is.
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
