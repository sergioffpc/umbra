// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The base color of a material network. The base color is the share of the
// light that a matte surface of the material sends back
// (include/umbra/render/backend/material/lambert.h). The denoiser reads it as
// the albedo. This is host code. It runs once per material at each commit. The
// devices then look the base color up by material id as they render.
//
// A surface's base color ρ is the albedo of its diffuse lobe. Albedo is the
// fraction of the light, arriving from every direction, that the surface
// scatters back. include/umbra/render/frontend/delegate/material.h defines
// BSDFs and albedo. ρ is the albedo of Lambert's BRDF f = ρ / π. ρ is given per
// channel, and lies in [0, 1] for a physical material.
//
// Every shading node that umbra reads names its base color with a color
// input. Some nodes also have a weight input, which scales the color:
//
//   shader node                          color input    weight      default
//   ND_UsdPreviewSurface_surfaceshader   diffuseColor   -           0.18
//   ND_standard_surface_surfaceshader    base_color     base        0.8 · 1
//   ND_open_pbr_surface_surfaceshader    base_color     base_weight 0.8 · 1
//   ND_gltf_pbr_surfaceshader            base_color     -           1
//   ND_oren_nayar_diffuse_bsdf           color          weight      0.18 · 1
//   ND_burley_diffuse_bsdf               color          weight      0.18 · 1
//
// The defaults are those that the MaterialX nodedefs declare. They stand for
// an input that the network does not give. A network's surface is one of
// these nodes. It may also be MaterialX's ND_surface, whose bsdf input
// connects to one of these nodes, usually one of the two BSDF nodes.
//
// Some materials have no single base color at commit. A color or weight
// that the network connects to another node, such as a texture or a primvar
// reader, varies over the surface. Such a material takes the base color of
// the fallback material, 18% gray. So do an OSL shader, a node outside the
// table, and an input of the wrong type. A material that does not
// translate gets the same gray.

#pragma once

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::material {

// The base color of the fallback material, in each channel. The fallback
// material is Lambert's BRDF of albedo 0.18. Photographers assume 0.18 as
// the mean reflectance of a scene.
inline constexpr float kFallbackBaseColor = 0.18F;

// The base color of the fallback material as a color: kFallbackBaseColor in
// each channel.
inline constexpr base::colorimetry::Color kFallbackColor{
    .rgb = {kFallbackBaseColor, kFallbackBaseColor, kFallbackBaseColor},
};

// Returns the base color of `material`, as linear RGB in ACEScg. The base
// color is the surface's color input times its weight input. It is
// kFallbackColor when the surface is not a node of the table above. It is
// also kFallbackColor when either input is connected or of the wrong type.
[[nodiscard]] base::colorimetry::Color BaseColorOf(
    const contract::prim::MaterialNetwork& material);

}  // namespace umbra::render::backend::material

UMBRA_ASSUME_NONNULL_END
