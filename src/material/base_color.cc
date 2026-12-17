// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Computes the base color of a material network. The base color is the
// share of the light that a matte surface of the material sends back. See
// include/umbra/material/base_color.h for the base color and the shading
// nodes that give it.
//
// How:
//
// 1. Take the node of the network's surface output. When that node is
//    MaterialX's ND_surface, take the node that its bsdf input connects to.
// 2. Find that node's shader in the table of shading nodes. The table gives
//    the names and defaults of its color and weight inputs.
// 3. Read each input's value from the node's parameters, or take its
//    default.
// 4. Give up on an input that connects to another node, or that holds a
//    value of the wrong type. The base color is then the fallback
//    material's.
// 5. Multiply the color by the weight, channel by channel.

#include "umbra/material/base_color.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/render_data.h"

namespace umbra::material {
namespace {

// The names of a shading node's color and weight inputs, and their
// defaults.
struct ShadingInputs {
  // The MaterialX nodedef id of the node, such as
  // ND_standard_surface_surfaceshader.
  std::string_view shader;
  // The name of the color input, and its default in each channel. The
  // default is 18% gray unless the nodedef declares another.
  std::string_view color;
  float default_color = kFallbackBaseColor;
  // The name of the weight input, and its default. The name is empty when
  // the node has no weight input.
  std::string_view weight;
  float default_weight = 1.0F;
};

// The shading nodes whose base color umbra reads. The names and defaults
// are those that the MaterialX nodedefs declare.
constexpr std::array kShadingNodes = {
    ShadingInputs{
        .shader = "ND_UsdPreviewSurface_surfaceshader",
        .color = "diffuseColor",
        .default_color = kFallbackBaseColor,
        .weight = "",
        .default_weight = 1.0F,
    },
    ShadingInputs{
        .shader = "ND_standard_surface_surfaceshader",
        .color = "base_color",
        .default_color = 0.8F,
        .weight = "base",
        .default_weight = 1.0F,
    },
    ShadingInputs{
        .shader = "ND_open_pbr_surface_surfaceshader",
        .color = "base_color",
        .default_color = 0.8F,
        .weight = "base_weight",
        .default_weight = 1.0F,
    },
    ShadingInputs{
        .shader = "ND_gltf_pbr_surfaceshader",
        .color = "base_color",
        .default_color = 1.0F,
        .weight = "",
        .default_weight = 1.0F,
    },
    ShadingInputs{
        .shader = "ND_oren_nayar_diffuse_bsdf",
        .color = "color",
        .default_color = kFallbackBaseColor,
        .weight = "weight",
        .default_weight = 1.0F,
    },
    ShadingInputs{
        .shader = "ND_burley_diffuse_bsdf",
        .color = "color",
        .default_color = kFallbackBaseColor,
        .weight = "weight",
        .default_weight = 1.0F,
    },
};

// The id of MaterialX's node that makes a surface shader of a BSDF, and the
// name of that node's BSDF input.
constexpr std::string_view kSurface = "ND_surface";
constexpr std::string_view kSurfaceBsdf = "bsdf";

// The node of `material` at `index`. Null when the index is out of range.
const device::MaterialNode* UMBRA_NULLABLE
NodeAt(const device::MaterialNetwork& material, std::uint32_t index) {
  return index < material.nodes.size()
             ? &material.nodes.subspan(index, 1).front()
             : nullptr;
}

// The node that holds the base color of `material`. That node is the
// surface, or the BSDF that an ND_surface surface connects to. Null when
// the surface is out of range, or when an ND_surface connects no BSDF.
const device::MaterialNode* UMBRA_NULLABLE
ShadingNodeOf(const device::MaterialNetwork& material) {
  const device::MaterialNode* UMBRA_NULLABLE const surface =
      NodeAt(material, material.surface.node);
  if (surface == nullptr || surface->kind != device::ShaderKind::kMaterialX ||
      surface->shader != kSurface) {
    return surface;
  }
  const auto bsdf = std::ranges::find(surface->connections, kSurfaceBsdf,
                                      &device::Connection::input);
  return bsdf == surface->connections.end() ? nullptr
                                            : NodeAt(material, bsdf->node);
}

// Whether `node` connects its input `input` to another node. A connected
// input varies over the surface, so it has no single value.
bool IsConnected(const device::MaterialNode& node, std::string_view input) {
  return std::ranges::contains(node.connections, input,
                               &device::Connection::input);
}

// The value that `node` gives its input `input`. Null when the node gives
// none.
const device::ParameterValue* UMBRA_NULLABLE
ValueOf(const device::MaterialNode& node, std::string_view input) {
  const auto parameter =
      std::ranges::find(node.parameters, input, &device::Parameter::name);
  return parameter == node.parameters.end() ? nullptr : &parameter->value;
}

// The color that `node` gives `input`. The color is `fallback` in each
// channel when the node gives no value. None when the input is connected,
// or when its value is not a color.
std::optional<device::Color> ColorInput(const device::MaterialNode& node,
                                        std::string_view input,
                                        float fallback) {
  if (IsConnected(node, input)) {
    return std::nullopt;
  }
  const device::ParameterValue* UMBRA_NULLABLE const value =
      ValueOf(node, input);
  if (value == nullptr) {
    return device::Color{.rgb = {fallback, fallback, fallback}};
  }
  if (const auto* const color = std::get_if<device::Color>(value)) {
    return *color;
  }
  if (const auto* const rgb = std::get_if<std::array<float, 3>>(value)) {
    return device::Color{.rgb = *rgb};
  }
  return std::nullopt;
}

// The weight that `node` gives `input`. The weight is `fallback` when the
// node gives no value, or when `input` is empty because the node has no
// weight input. None when the input is connected, or when its value is not
// a float.
std::optional<float> WeightInput(const device::MaterialNode& node,
                                 std::string_view input, float fallback) {
  if (input.empty()) {
    return fallback;
  }
  if (IsConnected(node, input)) {
    return std::nullopt;
  }
  const device::ParameterValue* UMBRA_NULLABLE const value =
      ValueOf(node, input);
  if (value == nullptr) {
    return fallback;
  }
  const auto* const weight = std::get_if<float>(value);
  return weight == nullptr ? std::nullopt : std::optional(*weight);
}

}  // namespace

device::Color BaseColorOf(const device::MaterialNetwork& material) {
  const device::MaterialNode* UMBRA_NULLABLE const node =
      ShadingNodeOf(material);
  if (node == nullptr || node->kind != device::ShaderKind::kMaterialX) {
    return kFallbackColor;
  }
  const auto* const inputs =
      std::ranges::find(kShadingNodes, node->shader, &ShadingInputs::shader);
  if (inputs == kShadingNodes.end()) {
    return kFallbackColor;
  }
  const std::optional<device::Color> color =
      ColorInput(*node, inputs->color, inputs->default_color);
  const std::optional<float> weight =
      WeightInput(*node, inputs->weight, inputs->default_weight);
  if (!color.has_value() || !weight.has_value()) {
    return kFallbackColor;
  }
  // The weight scales the color's light, channel by channel.
  const std::array<float, 3>& rgb = color->rgb;
  return device::Color{
      .rgb = {rgb.at(0) * *weight, rgb.at(1) * *weight, rgb.at(2) * *weight},
  };
}

}  // namespace umbra::material
