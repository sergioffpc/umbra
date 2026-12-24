// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra builds its two own materials, as networks of MaterialX nodes.
// include/umbra/render/frontend/delegate/own_materials.h says when a mesh gets
// each.
//
//   fallback        ND_oren_nayar_diffuse_bsdf ─▶ ND_surface
//   display color   displayColor primvar ─▶ to a color ─▶ UsdPreviewSurface

#include "umbra/render/frontend/delegate/own_materials.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "color_space.h"
#include "scene_index.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/contract/prim/material_network.h"
#include "umbra/contract/prim/primvar.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

// How much light umbra's own materials send back: 18%, the same in each ACEScg
// channel. It is their albedo
// (include/umbra/render/backend/material/lambert.h).
constexpr float kGray = 0.18F;

// A MaterialX node named `name` of the nodedef `shader`, for umbra's own
// materials. It has no parameters or connections. The caller adds them.
scene::MaterialNode MaterialXNode(std::string name, std::string shader) {
  return {
      .name = std::move(name),
      .kind = scene::ShaderKind::kMaterialX,
      .shader = std::move(shader),
      .parameters = {},
      .connections = {},
  };
}

}  // namespace

scene::MaterialNetwork FallbackMaterial() {
  // At its default roughness, 0, Oren-Nayar is Lambert's BSDF.
  scene::MaterialNode bsdf =
      MaterialXNode("diffuse", "ND_oren_nayar_diffuse_bsdf");
  bsdf.parameters.push_back({
      .name = "color",
      .value = scene::Color{.rgb = {kGray, kGray, kGray}},
  });
  scene::MaterialNode surface = MaterialXNode("surface", "ND_surface");
  surface.connections.push_back(
      {.input = "bsdf", .node = contract::prim::NodeIndex(0), .output = "out"});
  return {
      .path = std::string(kFallbackMaterial),
      .nodes = {std::move(bsdf), std::move(surface)},
      .surface = {.node = contract::prim::NodeIndex(1), .name = "out"},
  };
}

scene::MaterialNetwork DisplayColorMaterial() {
  scene::MaterialNode reader =
      MaterialXNode("displayColor", "ND_UsdPrimvarReader_vector3");
  reader.parameters.push_back(
      {.name = "varname", .value = std::string(kDisplayColor)});
  reader.parameters.push_back({
      .name = "fallback",
      .value = std::array<float, 3>{kGray, kGray, kGray},
  });
  // The reader gives a vector3, which MaterialX does not connect to a color.
  scene::MaterialNode color =
      MaterialXNode("color", "ND_convert_vector3_color3");
  color.connections.push_back(
      {.input = "in", .node = contract::prim::NodeIndex(0), .output = "out"});
  scene::MaterialNode surface =
      MaterialXNode("surface", "ND_UsdPreviewSurface_surfaceshader");
  surface.connections.push_back({
      .input = "diffuseColor",
      .node = contract::prim::NodeIndex(1),
      .output = "out",
  });
  return {
      .path = std::string(kDisplayColorMaterial),
      .nodes = {std::move(reader), std::move(color), std::move(surface)},
      .surface = {.node = contract::prim::NodeIndex(2), .name = "out"},
  };
}

void ConvertDisplayColor(pxr::HdSceneDelegate& delegate,
                         const pxr::SdfPath& prim_id,
                         std::vector<scene::Primvar>& primvars) {
  // Only a float displayColor of three components is a color to convert.
  const auto display =
      std::ranges::find_if(primvars, [](const scene::Primvar& primvar) {
        return primvar.name == kDisplayColor &&
               primvar.components == contract::prim::ComponentCount(3) &&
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

}  // namespace umbra::render::frontend::delegate
