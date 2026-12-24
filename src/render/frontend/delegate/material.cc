// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a material network from Hydra becomes umbra's own.
// include/umbra/render/frontend/delegate/material.h explains materials, BSDFs
// and networks, and include/umbra/base/bridge/ocio/ocio.h color spaces.
//
// 1. Find the nodes that matter. The walk starts at the node that gives the
//    surface, and follows the inputs back to the nodes that feed them. It takes
//    the nearest first, and each node once. A node that the surface does not
//    depend on is left out. A node's position in the walk is its index, and
//    connections name it by that.
// 2. Give each node its shader, the first of these that it has:
//    a. the id of a MaterialX nodedef, as it is;
//    b. the nodedef that a UsdPreviewSurface shader stands for;
//    c. the .oso file that its OSL:sourceAsset names.
//    A node with no shader fails the network.
// 3. Read each parameter that the scene gives:
//    a. a file is a texture, and gets its color space;
//    b. a color converts into ACEScg from its color space;
//    c. any other value is copied: a number, a string, a vector, a matrix or an
//       array.
//    A type that umbra does not take fails the network.
// 4. Record each connection: the input, the index of the node that feeds it,
//    and that node's output.
// 5. Record the output that is the surface. The other outputs that a material
//    may have, displacement and volume, are noted for a warning.
//
// A texture or a shader inside a package, a .usdz file, fails everything, and
// the error stops the render. After any other failure, the material renders as
// the fallback material, and the failure is the reason in the warning.

#include "umbra/render/frontend/delegate/material.h"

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
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/sdf/types.h>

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
#include <vector>

#include "asset.h"
#include "color_space.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/material_network.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

using ::umbra::base::core::Error;

// Returns the MaterialX nodedef of a UsdPreviewSurface node, as MaterialX's
// libraries/bxdf/usd_preview_surface.mtlx names it. Returns none for a
// shader that is not UsdPreviewSurface's. The primvar readers map by the
// type they read. float2 maps to vector2, and the float3 roles (normal,
// point, vector) to vector3.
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

// Returns the MaterialX nodedef of `shader_id`. A nodedef id stays as it
// is, and a UsdPreviewSurface shader maps to its nodedef. Returns none for
// any other shader.
std::optional<std::string> NodeDef(std::string_view shader_id) {
  if (shader_id.starts_with("ND_")) {
    return std::string(shader_id);
  }
  return PreviewSurfaceNodeDef(shader_id);
}

// Whether `type_name`, such as "color3f" or "color3f[]", is a type of the
// color role. A value of the color role is in a color space, and must
// convert into ACEScg. A float3 of another role, such as a normal, is not.
bool IsColorType(const pxr::TfToken& type_name) {
  if (type_name.IsEmpty()) {
    return false;
  }
  return pxr::SdfSchema::GetInstance().FindType(type_name).GetRole() ==
         pxr::SdfValueRoleNames->Color;
}

// Returns `value` as N floats, when it is a Gf vector or matrix of N
// components. `Single` and `Double` are the two precisions it may have.
// Returns none for another type.
template <std::size_t N, typename Single, typename Double>
std::optional<scene::ParameterValue> GfValue(const pxr::VtValue& value) {
  if (value.IsHolding<Single>()) {
    return Components<float, N>(value.UncheckedGet<Single>());
  }
  if (value.IsHolding<Double>()) {
    return Components<float, N>(value.UncheckedGet<Double>());
  }
  return std::nullopt;
}

// Copies the elements of a VtArray of T into a Container. Tokens become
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

// Reads `value` as a scalar or a string. Returns none for another type. A
// double narrows to a float, and a token becomes a string, because shaders
// read float and string.
std::optional<scene::ParameterValue> ScalarValue(const pxr::VtValue& value) {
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

// Reads `value` as an array of integers, floats or strings. Returns none
// for another type.
std::optional<scene::ParameterValue> ArrayValue(const pxr::VtValue& value) {
  if (value.IsHolding<pxr::VtIntArray>()) {
    return Elements<scene::HostBuffer<std::int32_t>>(
        value.UncheckedGet<pxr::VtIntArray>());
  }
  if (value.IsHolding<pxr::VtFloatArray>()) {
    return Elements<scene::HostBuffer<float>>(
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

// Reads a parameter that is neither a color nor an asset. Returns none for
// a type umbra does not take. Each reader is tried in turn, and the first
// that takes the value gives it.
std::optional<scene::ParameterValue> PlainValue(const pxr::VtValue& value) {
  using Reader = std::optional<scene::ParameterValue> (*)(const pxr::VtValue&);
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
    if (std::optional<scene::ParameterValue> read = reader(value);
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

// The numbers of a color parameter, ready to convert.
struct ColorNumbers {
  // The RGB triples. A color array's triples follow one another.
  std::vector<float> rgb;
  // The alpha of a color4. Alpha is a coverage, not a color, so it is not
  // converted.
  std::optional<float> alpha;
  // Whether the numbers go back as one color or as an array.
  ColorShape shape = ColorShape::kSingle;
};

// Returns the numbers of `value`, a color3, a color4 or a color3 array.
// Returns none for a value of another type.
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

// Returns the parameter value of `numbers`, once its RGB is converted. The
// value is a scene::Color, a scene::ColorAlpha, or a flat array of RGB
// triples.
scene::ParameterValue ColorValue(ColorNumbers numbers) {
  if (numbers.shape == ColorShape::kArray) {
    return scene::HostBuffer<float>(numbers.rgb.begin(), numbers.rgb.end());
  }
  const std::array<float, 3> rgb = {
      numbers.rgb.at(0),
      numbers.rgb.at(1),
      numbers.rgb.at(2),
  };
  if (numbers.alpha.has_value()) {
    return scene::ColorAlpha{.rgb = rgb, .alpha = *numbers.alpha};
  }
  return scene::Color{.rgb = rgb};
}

// Converts `color` into ACEScg from `color_space`, and returns its
// parameter value. An empty `color_space` means kDefaultColorSpace. Fails
// with the reason when OCIO cannot convert the color.
std::expected<std::optional<scene::ParameterValue>, std::string> ConvertedColor(
    ColorNumbers color, const pxr::TfToken& color_space) {
  if (auto converted = ConvertColorToAcescg(color_space, color.rgb);
      !converted.has_value()) {
    return std::unexpected(std::string(converted.error().message()));
  }
  return ColorValue(std::move(color));
}

// The node type info key of the .oso shader of an OSL node. UsdShade gives
// it for an info:sourceAsset of the OSL source type.
const pxr::TfToken& OslSourceAsset() {
  static const pxr::TfToken kName("OSL:sourceAsset");
  return kName;
}

// Translates the nodes of one network. It gathers the textures that do not
// resolve, and the error that stops the render.
class Translator {
 public:
  // Translates `network`, which must outlive the translator.
  explicit Translator(
      const pxr::HdMaterialNetworkInterface& network UMBRA_LIFETIMEBOUND)
      : network_(&network) {}

  // Translates the network, as TranslateMaterial says. Call it once.
  std::expected<TranslatedMaterial, Error> Translate();

 private:
  // Returns the nodes that the surface reaches through its connections, in
  // breadth-first order. The surface node comes first, and each node comes
  // once. Empty when no surface is connected.
  [[nodiscard]] pxr::TfTokenVector SurfaceNodes() const;
  // Returns the nodes that the inputs of the node `name` connect to.
  [[nodiscard]] pxr::TfTokenVector Upstream(const pxr::TfToken& name) const;
  // Builds the network of the nodes `names`, in that order, with its
  // surface. Fails with the reason on the first node that does not
  // translate.
  std::expected<scene::MaterialNetwork, std::string> Network(
      const pxr::TfTokenVector& names);
  // Returns the output that the surface terminal connects to. Fails when
  // there is none.
  std::expected<scene::NodeOutput, std::string> Surface();
  // Returns the path of the prim of the node `name`.
  [[nodiscard]] pxr::SdfPath NodePath(const pxr::TfToken& name) const;
  // Translates the node `name`: its shader, its parameters and its
  // connections. Fails with the reason, naming the node's path.
  std::expected<scene::MaterialNode, std::string> Node(
      const pxr::TfToken& name);
  // Returns the connections of every input of the node `name`.
  [[nodiscard]] std::expected<std::vector<scene::Connection>, std::string>
  Connections(const pxr::TfToken& name) const;
  // Returns the connections of the input `input` of the node `name`. An
  // input may connect to several outputs. Fails when a connection leads to
  // a node outside the walk.
  [[nodiscard]] std::expected<std::vector<scene::Connection>, std::string>
  Connect(const pxr::TfToken& name, const pxr::TfToken& input) const;
  // Gives `node` its kind and its shader.
  std::expected<void, std::string> AssignShader(const pxr::TfToken& name,
                                                scene::MaterialNode& node);
  // Gives `node` the .oso that its OSL:sourceAsset resolves to. Fails when
  // OSL:sourceAsset is not an asset, does not resolve, or is OSL source
  // that is not compiled.
  std::expected<void, std::string> AssignOslShader(const pxr::TfToken& name,
                                                   scene::MaterialNode& node);
  // Reads the parameter `param` of the node `name`, whose translation is
  // `node`. Returns none when the parameter is dropped: empty, or a texture
  // that does not resolve.
  std::expected<std::optional<scene::ParameterValue>, std::string> Value(
      const pxr::TfToken& name, const scene::MaterialNode& node,
      const pxr::TfToken& param);
  // Reads the texture `asset` of the node `name`, whose translation is
  // `node`. The texture carries the color space of its texels:
  // `color_space` as authored, else the node's default. Returns none when
  // the asset is empty or does not resolve. Fails when the color space is
  // not in the OCIO config.
  std::expected<std::optional<scene::ParameterValue>, std::string> Texture(
      const pxr::TfToken& name, const scene::MaterialNode& node,
      const pxr::SdfAssetPath& asset, const pxr::TfToken& color_space);
  // Returns the absolute file of an asset of the node `name`, or none when
  // the asset does not resolve. An asset inside a package records the
  // error that stops the render.
  std::optional<std::string> Resolve(const pxr::TfToken& name,
                                     const pxr::SdfAssetPath& asset);

  // The network being translated, not owned.
  const pxr::HdMaterialNetworkInterface* network_;
  // The index in the host network of each node that the walk gathered.
  std::map<pxr::TfToken, contract::prim::NodeIndex> indices_;
  // See TranslatedMaterial::unresolved.
  std::vector<UnresolvedTexture> unresolved_;
  // The first error that stops the render, if any.
  std::optional<Error> fatal_;
};

std::expected<TranslatedMaterial, Error> Translator::Translate() {
  const pxr::TfTokenVector names = SurfaceNodes();
  contract::prim::NodeIndex index;
  for (const pxr::TfToken& name : names) {
    indices_.emplace(name, index++);
  }
  // Network runs before `unresolved_` is moved, because designated
  // initializers run in order.
  TranslatedMaterial translated{
      .network = Network(names),
      .unresolved = std::move(unresolved_),
      .unsupported_terminals = {},
  };
  if (fatal_.has_value()) {
    return std::unexpected(*fatal_);
  }
  // Only the surface translates. Other terminals are noted when connected.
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
  // The loop reads `nodes` in order as it appends, so the walk is breadth
  // first.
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

std::expected<scene::MaterialNetwork, std::string> Translator::Network(
    const pxr::TfTokenVector& names) {
  scene::MaterialNetwork network{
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

std::expected<scene::NodeOutput, std::string> Translator::Surface() {
  const auto [connected, connection] =
      network_->GetTerminalConnection(pxr::HdMaterialTerminalTokens->surface);
  const auto found = indices_.find(connection.upstreamNodeName);
  if (!connected || found == indices_.end()) {
    return std::unexpected("no surface");
  }
  return scene::NodeOutput{
      .node = found->second,
      .name = connection.upstreamOutputName.GetString(),
  };
}

pxr::SdfPath Translator::NodePath(const pxr::TfToken& name) const {
  return network_->GetMaterialPrimPath().AppendPath(
      pxr::SdfPath(name.GetString()));
}

std::expected<scene::MaterialNode, std::string> Translator::Node(
    const pxr::TfToken& name) {
  scene::MaterialNode node{
      .name = name.GetString(),
      .kind = scene::ShaderKind::kMaterialX,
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

std::expected<std::vector<scene::Connection>, std::string>
Translator::Connections(const pxr::TfToken& name) const {
  std::vector<scene::Connection> connections;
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

std::expected<std::vector<scene::Connection>, std::string> Translator::Connect(
    const pxr::TfToken& name, const pxr::TfToken& input) const {
  std::vector<scene::Connection> connections;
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
    const pxr::TfToken& name, scene::MaterialNode& node) {
  // Tries a MaterialX nodedef first, then OSL, as ShaderSourceTypes orders
  // them.
  const pxr::TfToken shader_id = network_->GetNodeType(name);
  if (std::optional<std::string> nodedef = NodeDef(shader_id.GetString())) {
    node.kind = scene::ShaderKind::kMaterialX;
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
    const pxr::TfToken& name, scene::MaterialNode& node) {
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
  node.kind = scene::ShaderKind::kOsl;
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
    // Returns a value, so the walk goes on. The fatal error discards the
    // translation anyway.
    return asset.GetResolvedPath();
  }
  return std::move(*file);
}

std::expected<std::optional<scene::ParameterValue>, std::string>
Translator::Value(const pxr::TfToken& name, const scene::MaterialNode& node,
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
  // A color of a type that ColorComponents does not take, such as a color4
  // array, is read as a plain value, unconverted. It fails there.
  if (IsColorType(data.typeName)) {
    if (std::optional<ColorNumbers> color = ColorComponents(value)) {
      return ConvertedColor(std::move(*color), data.colorSpace);
    }
  }
  std::optional<scene::ParameterValue> plain = PlainValue(value);
  if (!plain.has_value()) {
    return std::unexpected(std::format(
        "a value of type {}, which umbra does not take", value.GetTypeName()));
  }
  return plain;
}

std::expected<std::optional<scene::ParameterValue>, std::string>
Translator::Texture(const pxr::TfToken& name, const scene::MaterialNode& node,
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
  // UsdPreviewSurface's texture reader defaults to auto, as its
  // specification defines.
  auto resolved_space = TextureColorSpace(
      color_space, *file,
      node.shader == "ND_UsdUVTexture" ? "auto" : kDefaultColorSpace);
  if (!resolved_space.has_value()) {
    return std::unexpected(resolved_space.error());
  }
  return scene::Texture{
      .file = std::move(*file),
      .color_space = std::move(*resolved_space),
  };
}

}  // namespace

std::expected<TranslatedMaterial, Error> TranslateMaterial(
    const pxr::HdMaterialNetworkInterface& network) {
  return Translator(network).Translate();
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

}  // namespace umbra::render::frontend::delegate
