// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra's own materials are built. src/delegate/own_materials.h says
// what they are.

#include "own_materials.h"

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
#include "host_copy.h"
#include "scene_index.h"
#include "umbra/core/log.h"

namespace umbra::delegate::internal {
namespace {

// The reflectance of umbra's diffuse materials: 18% gray. It is the albedo
// ρ of their Lambertian BRDF ρ / π, the same in each ACEScg channel.
constexpr float kGray = 0.18F;

// A MaterialX node named `name` of the nodedef `shader`, for umbra's own
// materials. It has no parameters or connections. The caller adds them.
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
