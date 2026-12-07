// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The translation of a Hydra material network into umbra's neutral
// material network, umbra's two materials, and the reads of assets and
// color spaces that materials and lights share. What a material, a BSDF
// and a network are is explained in src/delegate/material.h; color spaces
// in include/umbra/ext/ocio/ocio.h.
//
// How a network translates:
//   1. Walk the network from the node its surface terminal connects to,
//      breadth first through the inputs' connections, gathering each node
//      once: nodes no connection reaches from the surface are left out.
//      Each gathered node gets its index in the walk, by which connections
//      name it.
//   2. Give each node its shader: a MaterialX nodedef id as it is, the
//      nodedef of a UsdPreviewSurface shader, or else the .oso its
//      OSL:sourceAsset resolves to. A node with none fails the network.
//   3. Read each authored parameter: an asset is a texture, resolved by
//      Ar with its color space; a value of the color role is converted
//      into ACEScg from its color space; anything else is copied as a
//      scalar, a string, a vector or matrix of floats, or an array. A type
//      umbra does not take fails the network.
//   4. Record each input's connections as (input, upstream node index,
//      upstream output).
//   5. Record the surface output, and the other terminals connected
//      (displacement, volume) for the warnings.
// A texture or a shader inside a package fails the whole translation with
// an error that stops the render; anything else that fails is the reason
// the material renders with the fallback material.

#include "material.h"

#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix3f.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usdShade/udimUtils.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "gf.h"
#include "host_copy.h"
#include "scene_index.h"
#include "sync_counter.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The reflectance of umbra's diffuse materials: 18% gray, the albedo ρ of
// their Lambertian BRDF ρ / π, the same in each ACEScg channel.
constexpr float kGray = 0.18F;

// The MaterialX nodedef of a UsdPreviewSurface node, as MaterialX's
// libraries/bxdf/usd_preview_surface.mtlx names it; none for a shader
// that is not UsdPreviewSurface's. The primvar readers map by the type
// they read: float2 to vector2, the float3 roles (normal, point, vector)
// to vector3.
std::optional<std::string> PreviewSurfaceNodeDef(std::string_view shader_id) {
  static constexpr auto kNodeDefs =
      std::to_array<std::pair<std::string_view, std::string_view>>({
          {"UsdPreviewSurface", "ND_UsdPreviewSurface_surfaceshader"},
          {"UsdUVTexture", "ND_UsdUVTexture"},
          {"UsdTransform2d", "ND_UsdTransform2d"},
          {"UsdPrimvarReader_float", "ND_UsdPrimvarReader_float"},
          {"UsdPrimvarReader_float2", "ND_UsdPrimvarReader_vector2"},
          {"UsdPrimvarReader_float3", "ND_UsdPrimvarReader_vector3"},
          {"UsdPrimvarReader_float4", "ND_UsdPrimvarReader_vector4"},
          {"UsdPrimvarReader_normal", "ND_UsdPrimvarReader_vector3"},
          {"UsdPrimvarReader_point", "ND_UsdPrimvarReader_vector3"},
          {"UsdPrimvarReader_vector", "ND_UsdPrimvarReader_vector3"},
          {"UsdPrimvarReader_int", "ND_UsdPrimvarReader_integer"},
          {"UsdPrimvarReader_string", "ND_UsdPrimvarReader_string"},
          {"UsdPrimvarReader_matrix", "ND_UsdPrimvarReader_matrix44"},
          {"UsdPrimvarReader_bool", "ND_UsdPrimvarReader_boolean"},
      });
  for (const auto& [usd, nodedef] : kNodeDefs) {
    if (usd == shader_id) {
      return std::string(nodedef);
    }
  }
  return std::nullopt;
}

// The MaterialX nodedef of `shader_id`: a nodedef as it is, or
// UsdPreviewSurface's; none for another.
std::optional<std::string> NodeDef(std::string_view shader_id) {
  if (shader_id.starts_with("ND_")) {
    return std::string(shader_id);
  }
  return PreviewSurfaceNodeDef(shader_id);
}

// Whether `type_name` ("color3f", "color3f[]") is a type of the color role:
// a value in a color space, which must be converted into ACEScg; a float3
// of another role (a normal, a vector) is not.
bool IsColorType(const pxr::TfToken& type_name) {
  if (type_name.IsEmpty()) {
    return false;
  }
  return pxr::SdfSchema::GetInstance().FindType(type_name).GetRole() ==
         pxr::SdfValueRoleNames->Color;
}

// The value of `value`, a Gf vector or matrix of N components of either
// `Single` or `Double` precision, as floats; none for another type.
template <std::size_t N, typename Single, typename Double>
std::optional<host::ParameterValue> GfValue(const pxr::VtValue& value) {
  if (value.IsHolding<Single>()) {
    return Components<float, N>(value.UncheckedGet<Single>());
  }
  if (value.IsHolding<Double>()) {
    return Components<float, N>(value.UncheckedGet<Double>());
  }
  return std::nullopt;
}

// The elements of a VtArray of T, as a Container of them; tokens become
// strings.
template <typename Container, typename T>
Container Elements(const pxr::VtArray<T>& array) {
  Container elements;
  elements.reserve(array.size());
  for (const T& element : array) {
    if constexpr (std::is_same_v<T, pxr::TfToken>) {
      elements.push_back(element.GetString());
    } else {
      elements.emplace_back(element);
    }
  }
  return elements;
}

// A scalar or a string; none for another type. A double narrows to a
// float and a token becomes a string: shaders read float and string.
std::optional<host::ParameterValue> ScalarValue(const pxr::VtValue& value) {
  if (value.IsHolding<bool>()) {
    return value.UncheckedGet<bool>();
  }
  if (value.IsHolding<int>()) {
    return std::int32_t{value.UncheckedGet<int>()};
  }
  if (value.IsHolding<float>()) {
    return value.UncheckedGet<float>();
  }
  if (value.IsHolding<double>()) {
    return static_cast<float>(value.UncheckedGet<double>());
  }
  if (value.IsHolding<pxr::TfToken>()) {
    return value.UncheckedGet<pxr::TfToken>().GetString();
  }
  if (value.IsHolding<std::string>()) {
    return value.UncheckedGet<std::string>();
  }
  return std::nullopt;
}

// An array of integers, floats or strings; none for another type.
std::optional<host::ParameterValue> ArrayValue(const pxr::VtValue& value) {
  if (value.IsHolding<pxr::VtIntArray>()) {
    return Elements<host::HostBuffer<std::int32_t>>(
        value.UncheckedGet<pxr::VtIntArray>());
  }
  if (value.IsHolding<pxr::VtFloatArray>()) {
    return Elements<host::HostBuffer<float>>(
        value.UncheckedGet<pxr::VtFloatArray>());
  }
  if (value.IsHolding<pxr::VtStringArray>()) {
    return Elements<std::vector<std::string>>(
        value.UncheckedGet<pxr::VtStringArray>());
  }
  if (value.IsHolding<pxr::VtTokenArray>()) {
    return Elements<std::vector<std::string>>(
        value.UncheckedGet<pxr::VtTokenArray>());
  }
  return std::nullopt;
}

// The value of a parameter that is neither a color nor an asset; none for a
// type umbra does not take. Each reader is tried in turn, the first that
// takes the value giving it.
std::optional<host::ParameterValue> PlainValue(const pxr::VtValue& value) {
  using Reader = std::optional<host::ParameterValue> (*)(const pxr::VtValue&);
  static constexpr std::array<Reader, 7> kReaders = {
      ScalarValue,
      GfValue<2, pxr::GfVec2f, pxr::GfVec2d>,
      GfValue<3, pxr::GfVec3f, pxr::GfVec3d>,
      GfValue<4, pxr::GfVec4f, pxr::GfVec4d>,
      GfValue<9, pxr::GfMatrix3f, pxr::GfMatrix3d>,
      GfValue<16, pxr::GfMatrix4f, pxr::GfMatrix4d>,
      ArrayValue,
  };
  for (const Reader reader : kReaders) {
    if (std::optional<host::ParameterValue> read = reader(value);
        read.has_value()) {
      return read;
    }
  }
  return std::nullopt;
}

// Whether a color parameter is one color or an array of them.
enum class ColorShape : std::uint8_t {
  // A color3 or a color4.
  kSingle,
  // A color3 array.
  kArray,
};

// The numbers of a color parameter, to convert.
struct ColorNumbers {
  // Its RGB triples, those of a color array one after another.
  std::vector<float> rgb;
  // The alpha of a color4, which is a coverage, not a color, and is not
  // converted.
  std::optional<float> alpha;
  // Whether it goes back as one color or as an array.
  ColorShape shape = ColorShape::kSingle;
};

// The numbers of `value`, a color3, a color4 or a color3 array; none for a
// value of another type.
std::optional<ColorNumbers> ColorComponents(const pxr::VtValue& value) {
  if (auto rgb = GfValue<3, pxr::GfVec3f, pxr::GfVec3d>(value)) {
    const auto& triple = std::get<std::array<float, 3>>(*rgb);
    return ColorNumbers{
        .rgb = {triple.begin(), triple.end()},
        .alpha = std::nullopt,
        .shape = ColorShape::kSingle,
    };
  }
  if (auto rgba = GfValue<4, pxr::GfVec4f, pxr::GfVec4d>(value)) {
    const auto& quad = std::get<std::array<float, 4>>(*rgba);
    return ColorNumbers{
        .rgb = {quad.at(0), quad.at(1), quad.at(2)},
        .alpha = quad.at(3),
        .shape = ColorShape::kSingle,
    };
  }
  if (value.IsHolding<pxr::VtVec3fArray>()) {
    ColorNumbers numbers{
        .rgb = {},
        .alpha = std::nullopt,
        .shape = ColorShape::kArray,
    };
    for (const pxr::GfVec3f& color : value.UncheckedGet<pxr::VtVec3fArray>()) {
      const std::array<float, 3> triple = Components<float, 3>(color);
      numbers.rgb.insert(numbers.rgb.end(), triple.begin(), triple.end());
    }
    return numbers;
  }
  return std::nullopt;
}

// The parameter value of `numbers`, once its RGB is converted: a
// host::Color, a host::ColorAlpha, or a flat array of RGB triples.
host::ParameterValue ColorValue(ColorNumbers numbers) {
  if (numbers.shape == ColorShape::kArray) {
    return host::HostBuffer<float>(numbers.rgb.begin(), numbers.rgb.end());
  }
  const std::array<float, 3> rgb = {
      numbers.rgb.at(0),
      numbers.rgb.at(1),
      numbers.rgb.at(2),
  };
  if (numbers.alpha.has_value()) {
    return host::ColorAlpha{.rgb = rgb, .alpha = *numbers.alpha};
  }
  return host::Color{.rgb = rgb};
}

// The parameter value of `color`, converted into ACEScg from `color_space`,
// kDefaultColorSpace when empty. Fails with why when OCIO cannot convert
// it.
std::expected<std::optional<host::ParameterValue>, std::string> ConvertedColor(
    ColorNumbers color, const pxr::TfToken& color_space) {
  if (auto converted = ConvertColorToAcescg(color_space, color.rgb);
      !converted.has_value()) {
    return std::unexpected(std::string(converted.error().message()));
  }
  return ColorValue(std::move(color));
}

// The first file of `file`: the first tile of a UDIM set (a path with
// <UDIM> in it, which stands for 1001, 1002, ...), the file itself
// otherwise; none when a UDIM set has no tile.
std::optional<std::string> FirstFile(const std::string& file) {
  if (!pxr::UsdShadeUdimUtils::IsUdimIdentifier(file)) {
    return file;
  }
  const auto tiles =
      pxr::UsdShadeUdimUtils::ResolveUdimTilePaths(file, pxr::SdfLayerHandle());
  if (tiles.empty()) {
    return std::nullopt;
  }
  return tiles.front().first;
}

// The node type info key of the .oso shader of an OSL node, as UsdShade
// gives an info:sourceAsset of the OSL source type.
const pxr::TfToken& OslSourceAsset() {
  static const pxr::TfToken kName("OSL:sourceAsset");
  return kName;
}

// Translates the nodes of one network, gathering the textures that do not
// resolve and the error that stops the render.
class Translator {
 public:
  // Translates `network`, which must outlive it.
  explicit Translator(
      const pxr::HdMaterialNetworkInterface& network UMBRA_LIFETIMEBOUND)
      : network_(&network) {}

  // Translates the network: see TranslateMaterial. Call it once.
  std::expected<TranslatedMaterial, Error> Translate();

 private:
  // The nodes the surface reaches through its connections, itself first,
  // each once, in breadth-first order; empty when no surface is connected.
  [[nodiscard]] pxr::TfTokenVector SurfaceNodes() const;
  // The nodes the inputs of the node `name` connect to.
  [[nodiscard]] pxr::TfTokenVector Upstream(const pxr::TfToken& name) const;
  // The network of the nodes `names`, in that order, with its surface;
  // fails with why on the first node that does not translate.
  std::expected<host::MaterialNetwork, std::string> Network(
      const pxr::TfTokenVector& names);
  // The output the surface is; fails when there is none.
  std::expected<host::NodeOutput, std::string> Surface();
  // The path of the prim of the node `name`.
  [[nodiscard]] pxr::SdfPath NodePath(const pxr::TfToken& name) const;
  // The node `name`: its shader, its parameters and its connections; fails
  // with why it does not translate, naming the node's path.
  std::expected<host::MaterialNode, std::string> Node(const pxr::TfToken& name);
  // The connections of every input of the node `name`.
  [[nodiscard]] std::expected<std::vector<host::Connection>, std::string>
  Connections(const pxr::TfToken& name) const;
  // The connections of the input `input` of the node `name`: an input may
  // connect to several outputs. Fails when one is to a node outside the
  // walk.
  [[nodiscard]] std::expected<std::vector<host::Connection>, std::string>
  Connect(const pxr::TfToken& name, const pxr::TfToken& input) const;
  // Gives `node` its kind and its shader.
  std::expected<void, std::string> AssignShader(const pxr::TfToken& name,
                                                host::MaterialNode& node);
  // Gives `node` the .oso its OSL:sourceAsset resolves to; fails when it is
  // not an asset, does not resolve or is OSL source, not compiled.
  std::expected<void, std::string> AssignOslShader(const pxr::TfToken& name,
                                                   host::MaterialNode& node);
  // The value of the parameter `param` of the node `name`, of `node`; none
  // when it is dropped (empty, or a texture that does not resolve).
  std::expected<std::optional<host::ParameterValue>, std::string> Value(
      const pxr::TfToken& name, const host::MaterialNode& node,
      const pxr::TfToken& param);
  // The texture `asset` of the node `name`, of `node`, with the color space
  // of its texels: `color_space` as authored, else the node's default.
  // None when it is empty or does not resolve; fails when its color space
  // is not in the OCIO config.
  std::expected<std::optional<host::ParameterValue>, std::string> Texture(
      const pxr::TfToken& name, const host::MaterialNode& node,
      const pxr::SdfAssetPath& asset, const pxr::TfToken& color_space);
  // The absolute file of an asset of the node `name`, or none when it does
  // not resolve. An asset inside a package records the error that stops
  // the render.
  std::optional<std::string> Resolve(const pxr::TfToken& name,
                                     const pxr::SdfAssetPath& asset);

  // The network translated, not owned.
  const pxr::HdMaterialNetworkInterface* network_;
  // The index in the host network of each node the walk gathered.
  std::map<pxr::TfToken, std::size_t> indices_;
  // See TranslatedMaterial::unresolved.
  std::vector<UnresolvedTexture> unresolved_;
  // The first error that stops the render, if any.
  std::optional<Error> fatal_;
};

std::expected<TranslatedMaterial, Error> Translator::Translate() {
  const pxr::TfTokenVector names = SurfaceNodes();
  for (std::size_t i = 0; i < names.size(); ++i) {
    indices_.emplace(names.at(i), i);
  }
  // Network runs before `unresolved_` is moved: the member initializers
  // run in order.
  TranslatedMaterial translated{
      .network = Network(names),
      .unresolved = std::move(unresolved_),
      .unsupported_terminals = {},
  };
  if (fatal_.has_value()) {
    return std::unexpected(*fatal_);
  }
  // Only the surface is translated; the others are noted when connected.
  for (const pxr::TfToken& terminal : network_->GetTerminalNames()) {
    if (terminal != pxr::HdMaterialTerminalTokens->surface &&
        network_->GetTerminalConnection(terminal).first) {
      translated.unsupported_terminals.push_back(terminal.GetString());
    }
  }
  return translated;
}

pxr::TfTokenVector Translator::SurfaceNodes() const {
  const auto [connected, surface] =
      network_->GetTerminalConnection(pxr::HdMaterialTerminalTokens->surface);
  if (!connected) {
    return {};
  }
  pxr::TfTokenVector nodes = {surface.upstreamNodeName};
  // `nodes` grows as the walk finds the nodes upstream of those it holds.
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const pxr::TfTokenVector upstream = Upstream(nodes.at(i));
    for (const pxr::TfToken& node :
         upstream | std::views::filter([&nodes](const pxr::TfToken& found) {
           return !std::ranges::contains(nodes, found);
         })) {
      nodes.push_back(node);
    }
  }
  return nodes;
}

pxr::TfTokenVector Translator::Upstream(const pxr::TfToken& name) const {
  pxr::TfTokenVector upstream;
  for (const pxr::TfToken& input :
       network_->GetNodeInputConnectionNames(name)) {
    for (const auto& connection :
         network_->GetNodeInputConnection(name, input)) {
      upstream.push_back(connection.upstreamNodeName);
    }
  }
  return upstream;
}

std::expected<host::MaterialNetwork, std::string> Translator::Network(
    const pxr::TfTokenVector& names) {
  host::MaterialNetwork network{
      .path = network_->GetMaterialPrimPath().GetString(),
      .nodes = {},
      .surface = {},
  };
  for (const pxr::TfToken& name : names) {
    auto node = Node(name);
    if (!node.has_value()) {
      return std::unexpected(node.error());
    }
    network.nodes.push_back(std::move(*node));
  }
  auto surface = Surface();
  if (!surface.has_value()) {
    return std::unexpected(surface.error());
  }
  network.surface = std::move(*surface);
  return network;
}

std::expected<host::NodeOutput, std::string> Translator::Surface() {
  const auto [connected, connection] =
      network_->GetTerminalConnection(pxr::HdMaterialTerminalTokens->surface);
  const auto found = indices_.find(connection.upstreamNodeName);
  if (!connected || found == indices_.end()) {
    return std::unexpected("no surface");
  }
  return host::NodeOutput{
      .node = found->second,
      .name = connection.upstreamOutputName.GetString(),
  };
}

pxr::SdfPath Translator::NodePath(const pxr::TfToken& name) const {
  return network_->GetMaterialPrimPath().AppendPath(
      pxr::SdfPath(name.GetString()));
}

std::expected<host::MaterialNode, std::string> Translator::Node(
    const pxr::TfToken& name) {
  host::MaterialNode node{
      .name = name.GetString(),
      .kind = host::ShaderKind::kMaterialX,
      .shader = {},
      .parameters = {},
      .connections = {},
  };
  if (auto shader = AssignShader(name, node); !shader.has_value()) {
    return std::unexpected(shader.error());
  }
  for (const pxr::TfToken& param :
       network_->GetAuthoredNodeParameterNames(name)) {
    auto value = Value(name, node, param);
    if (!value.has_value()) {
      return std::unexpected(std::format("{}.{}: {}",
                                         NodePath(name).GetString(),
                                         param.GetString(), value.error()));
    }
    if (value->has_value()) {
      node.parameters.push_back({
          .name = param.GetString(),
          .value = std::move(**value),
      });
    }
  }
  auto connections = Connections(name);
  if (!connections.has_value()) {
    return std::unexpected(connections.error());
  }
  node.connections = std::move(*connections);
  return node;
}

std::expected<std::vector<host::Connection>, std::string>
Translator::Connections(const pxr::TfToken& name) const {
  std::vector<host::Connection> connections;
  for (const pxr::TfToken& input :
       network_->GetNodeInputConnectionNames(name)) {
    auto connected = Connect(name, input);
    if (!connected.has_value()) {
      return std::unexpected(connected.error());
    }
    connections.append_range(std::move(*connected));
  }
  return connections;
}

std::expected<std::vector<host::Connection>, std::string> Translator::Connect(
    const pxr::TfToken& name, const pxr::TfToken& input) const {
  std::vector<host::Connection> connections;
  for (const auto& connection : network_->GetNodeInputConnection(name, input)) {
    const auto found = indices_.find(connection.upstreamNodeName);
    if (found == indices_.end()) {
      return std::unexpected(
          std::format("{}.{} connects to {}, which is not in the network",
                      NodePath(name).GetString(), input.GetString(),
                      connection.upstreamNodeName.GetString()));
    }
    connections.push_back({
        .input = input.GetString(),
        .node = found->second,
        .output = connection.upstreamOutputName.GetString(),
    });
  }
  return connections;
}

std::expected<void, std::string> Translator::AssignShader(
    const pxr::TfToken& name, host::MaterialNode& node) {
  // A MaterialX nodedef first, then OSL, as ShaderSourceTypes orders them.
  const pxr::TfToken shader_id = network_->GetNodeType(name);
  if (std::optional<std::string> nodedef = NodeDef(shader_id.GetString())) {
    node.kind = host::ShaderKind::kMaterialX;
    node.shader = std::move(*nodedef);
    return {};
  }
  if (!network_->GetNodeTypeInfoValue(name, OslSourceAsset()).IsEmpty()) {
    return AssignOslShader(name, node);
  }
  return std::unexpected(
      shader_id.IsEmpty()
          ? std::format("{} has no MaterialX nodedef nor OSL shader",
                        NodePath(name).GetString())
          : std::format("{} has the shader {}, which is not a MaterialX "
                        "nodedef",
                        NodePath(name).GetString(), shader_id.GetString()));
}

std::expected<void, std::string> Translator::AssignOslShader(
    const pxr::TfToken& name, host::MaterialNode& node) {
  const pxr::VtValue asset =
      network_->GetNodeTypeInfoValue(name, OslSourceAsset());
  if (!asset.IsHolding<pxr::SdfAssetPath>()) {
    return std::unexpected(std::format("{}: OSL:sourceAsset is not an asset",
                                       NodePath(name).GetString()));
  }
  const auto& path = asset.UncheckedGet<pxr::SdfAssetPath>();
  std::optional<std::string> file = Resolve(name, path);
  if (!file.has_value()) {
    return std::unexpected(std::format("{}: the shader {} does not resolve",
                                       NodePath(name).GetString(),
                                       path.GetAssetPath()));
  }
  if (!file->ends_with(".oso")) {
    return std::unexpected(
        std::format("{}: the shader {} is not compiled (.oso)",
                    NodePath(name).GetString(), *file));
  }
  node.kind = host::ShaderKind::kOsl;
  node.shader = std::move(*file);
  return {};
}

std::optional<std::string> Translator::Resolve(const pxr::TfToken& name,
                                               const pxr::SdfAssetPath& asset) {
  auto file = ResolveAsset(asset, NodePath(name));
  if (!file.has_value()) {
    if (!fatal_.has_value()) {
      fatal_ = std::move(file.error());
    }
    // Returns a value, so that the walk goes on; the fatal error discards
    // the translation anyway.
    return asset.GetResolvedPath();
  }
  return std::move(*file);
}

std::expected<std::optional<host::ParameterValue>, std::string>
Translator::Value(const pxr::TfToken& name, const host::MaterialNode& node,
                  const pxr::TfToken& param) {
  const pxr::HdMaterialNetworkInterface::NodeParamData data =
      network_->GetNodeParameterData(name, param);
  const pxr::VtValue& value = data.value;
  if (value.IsEmpty()) {
    return std::nullopt;
  }
  if (value.IsHolding<pxr::SdfAssetPath>()) {
    return Texture(name, node, value.UncheckedGet<pxr::SdfAssetPath>(),
                   data.colorSpace);
  }
  // A color of a type ColorComponents does not take (a color4 array) is
  // read as a plain value, unconverted, and fails there.
  if (IsColorType(data.typeName)) {
    if (std::optional<ColorNumbers> color = ColorComponents(value)) {
      return ConvertedColor(std::move(*color), data.colorSpace);
    }
  }
  std::optional<host::ParameterValue> plain = PlainValue(value);
  if (!plain.has_value()) {
    return std::unexpected(std::format(
        "a value of type {}, which umbra does not take", value.GetTypeName()));
  }
  return plain;
}

std::expected<std::optional<host::ParameterValue>, std::string>
Translator::Texture(const pxr::TfToken& name, const host::MaterialNode& node,
                    const pxr::SdfAssetPath& asset,
                    const pxr::TfToken& color_space) {
  if (asset.GetAssetPath().empty()) {
    return std::nullopt;
  }
  std::optional<std::string> file = Resolve(name, asset);
  if (!file.has_value()) {
    unresolved_.push_back({
        .node = NodePath(name),
        .asset = asset.GetAssetPath(),
    });
    return std::nullopt;
  }
  // UsdPreviewSurface's texture reader defaults to auto, as it defines.
  auto resolved_space = TextureColorSpace(
      color_space, *file,
      node.shader == "ND_UsdUVTexture" ? "auto" : kDefaultColorSpace);
  if (!resolved_space.has_value()) {
    return std::unexpected(resolved_space.error());
  }
  return host::Texture{
      .file = std::move(*file),
      .color_space = std::move(*resolved_space),
  };
}

// A MaterialX node named `name` of the nodedef `shader`, with no
// parameters or connections yet: for umbra's own materials.
host::MaterialNode MaterialXNode(std::string name, std::string shader) {
  return {
      .name = std::move(name),
      .kind = host::ShaderKind::kMaterialX,
      .shader = std::move(shader),
      .parameters = {},
      .connections = {},
  };
}

}  // namespace

std::expected<TranslatedMaterial, Error> TranslateMaterial(
    const pxr::HdMaterialNetworkInterface& network) {
  return Translator(network).Translate();
}

namespace {

// The translation of a material prim before it syncs, and after its host
// copy is committed: no network.
TranslatedMaterial NotSynced() {
  return {
      .network = std::unexpected("not synced"),
      .unresolved = {},
      .unsupported_terminals = {},
  };
}

}  // namespace

MaterialPrim::MaterialPrim(const pxr::SdfPath& prim_id,
                           SyncCounter* UMBRA_NULLABLE counter)
    : pxr::HdMaterial(prim_id), counter_(counter), translation_(NotSynced()) {}

void MaterialPrim::FreeHostCopy() {
  translation_ = NotSynced();
  changed_ = Changed::kNo;
}

pxr::HdDirtyBits MaterialPrim::GetInitialDirtyBitsMask() const {
  return pxr::HdMaterial::AllDirty;
}

void MaterialPrim::Sync(pxr::HdSceneDelegate* scene_delegate,
                        pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                        pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, render::PrimType::kMaterial);
  *dirty_bits = pxr::HdMaterial::Clean;
  // A fallback prim translates nothing.
  if (counter_ == nullptr) {
    return;
  }
  const pxr::HdContainerDataSourceHandle prim =
      PrimDataSource(*scene_delegate, GetId());
  // The network of the first render context of MaterialRenderContexts the
  // material authors.
  const pxr::HdMaterialNetworkSchema schema =
      pxr::HdMaterialSchema::GetFromParent(prim).GetMaterialNetwork(
          MaterialRenderContexts());
  if (schema.IsDefined()) {
    const pxr::HdDataSourceMaterialNetworkInterface network(
        GetId(), schema.GetContainer(), prim);
    translation_ = TranslateMaterial(network);
  } else {
    translation_ = TranslatedMaterial{
        .network = std::unexpected("no MaterialX or universal surface"),
        .unresolved = {},
        .unsupported_terminals = {},
    };
  }
  changed_ = Changed::kYes;
  counter_->Add(1);
  if (const host::MaterialNetwork* synced = network(); synced != nullptr) {
    const std::size_t nodes = synced->nodes.size();
    UMBRA_LOG_TRACE(kUsd, "synced {} ({} node{})", GetId().GetString(), nodes,
                    nodes == 1 ? "" : "s");
  } else {
    UMBRA_LOG_TRACE(kUsd, "synced {}", GetId().GetString());
  }
}

const host::MaterialNetwork* UMBRA_NULLABLE MaterialPrim::network() const {
  if (!translation_.has_value() || !translation_->network.has_value()) {
    return nullptr;
  }
  return &*translation_->network;
}

const pxr::TfTokenVector& MaterialRenderContexts() {
  static const pxr::TfTokenVector kContexts = {
      pxr::TfToken("mtlx"),
      pxr::HdMaterialSchemaTokens->universalRenderContext,
  };
  return kContexts;
}

const pxr::TfTokenVector& ShaderSourceTypes() {
  static const pxr::TfTokenVector kTypes = {
      pxr::TfToken("mtlx"),
      pxr::TfToken("OSL"),
  };
  return kTypes;
}

host::MaterialNetwork FallbackMaterial() {
  // Oren-Nayar at its default roughness, 0, is Lambert's BRDF.
  host::MaterialNode bsdf =
      MaterialXNode("diffuse", "ND_oren_nayar_diffuse_bsdf");
  bsdf.parameters.push_back({
      .name = "color",
      .value = host::Color{.rgb = {kGray, kGray, kGray}},
  });
  host::MaterialNode surface = MaterialXNode("surface", "ND_surface");
  surface.connections.push_back({.input = "bsdf", .node = 0, .output = "out"});
  return {
      .path = std::string(kFallbackMaterial),
      .nodes = {std::move(bsdf), std::move(surface)},
      .surface = {.node = 1, .name = "out"},
  };
}

host::MaterialNetwork DisplayColorMaterial() {
  host::MaterialNode reader =
      MaterialXNode("displayColor", "ND_UsdPrimvarReader_vector3");
  reader.parameters.push_back(
      {.name = "varname", .value = std::string(kDisplayColor)});
  reader.parameters.push_back({
      .name = "fallback",
      .value = std::array<float, 3>{kGray, kGray, kGray},
  });
  // The reader gives a vector3, which MaterialX does not connect to a color.
  host::MaterialNode color =
      MaterialXNode("color", "ND_convert_vector3_color3");
  color.connections.push_back({.input = "in", .node = 0, .output = "out"});
  host::MaterialNode surface =
      MaterialXNode("surface", "ND_UsdPreviewSurface_surfaceshader");
  surface.connections.push_back(
      {.input = "diffuseColor", .node = 1, .output = "out"});
  return {
      .path = std::string(kDisplayColorMaterial),
      .nodes = {std::move(reader), std::move(color), std::move(surface)},
      .surface = {.node = 2, .name = "out"},
  };
}

std::expected<std::optional<std::string>, Error> ResolveAsset(
    const pxr::SdfAssetPath& asset, const pxr::SdfPath& owner) {
  // Hydra hands assets over already resolved by Ar.
  const std::string& resolved = asset.GetResolvedPath();
  if (resolved.empty()) {
    return std::nullopt;
  }
  if (pxr::ArIsPackageRelativePath(resolved)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: {} is inside the package {}, and umbra reads only "
                    "files on disk",
                    owner.GetString(), asset.GetAssetPath(),
                    pxr::ArSplitPackageRelativePathOuter(resolved).first)));
  }
  return resolved;
}

bool IsSrgb(const std::string& file) {
  const std::optional<std::string> first = FirstFile(file);
  if (!first.has_value()) {
    return false;
  }
  // Hio applies USD's convention when the file's metadata does not say.
  const pxr::HioImageSharedPtr image = pxr::HioImage::OpenForReading(*first);
  return image != nullptr && image->IsColorSpaceSRGB();
}

std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback) {
  std::string name =
      authored.IsEmpty() ? std::string(fallback) : authored.GetString();
  if (name == "auto") {
    name = IsSrgb(file) ? "sRGB" : "raw";
  }
  // UsdUVTexture's sourceColorSpace names sRGB as no config does.
  if (name == "sRGB") {
    name = "srgb_texture";
  }
  return ext::ocio::ColorSpaceName(name).transform_error(
      [](const Error& error) { return std::string(error.message()); });
}

std::expected<void, Error> ConvertColorToAcescg(const pxr::TfToken& color_space,
                                                std::span<float> rgb) {
  return ext::ocio::ConvertToAcescg(
      color_space.IsEmpty() ? kDefaultColorSpace : color_space.GetString(),
      rgb);
}

void ConvertDisplayColor(pxr::HdSceneDelegate& delegate,
                         const pxr::SdfPath& prim_id,
                         std::vector<host::Primvar>& primvars) {
  // Only a float displayColor of three components is a color to convert.
  const auto display =
      std::ranges::find_if(primvars, [](const host::Primvar& primvar) {
        return primvar.name == kDisplayColor && primvar.components == 3 &&
               std::holds_alternative<std::vector<float>>(primvar.values);
      });
  if (display == primvars.end()) {
    return;
  }
  static const pxr::TfToken kName{std::string(kDisplayColor)};
  const pxr::HdTokenDataSourceHandle authored =
      pxr::HdPrimvarsSchema::GetFromParent(PrimDataSource(delegate, prim_id))
          .GetPrimvar(kName)
          .GetColorSpace();
  const pxr::TfToken color_space =
      authored != nullptr ? authored->GetTypedValue(0.0F) : pxr::TfToken();
  auto converted = ConvertColorToAcescg(
      color_space, std::get<std::vector<float>>(display->values));
  if (!converted.has_value()) {
    UMBRA_LOG_WARNING(kUsd, "{}: displayColor dropped: {}", prim_id.GetString(),
                      converted.error().message());
    primvars.erase(display);
  }
}

}  // namespace umbra::delegate::internal
