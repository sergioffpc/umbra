// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The base color of a material network: the color the placeholder
// integrator gives a surface (include/umbra/integrator/placeholder.h), and the
// albedo the denoiser reads. Host code, once per material at each commit; the
// devices look the result up by material id as they render.
//
// A surface's base color is the reflectance of its diffuse lobe, ρ, the
// albedo of Lambert's BRDF f = ρ / π: the fraction of the light arriving
// from every direction that it scatters back, per channel, in [0, 1] for a
// physical material (see src/delegate/material.h for BSDFs and albedo).
// Every shading model umbra takes names it with a color input and, for
// some, a weight that scales it:
//
//   shader node                          color input    weight      default
//   ND_UsdPreviewSurface_surfaceshader   diffuseColor   -           0.18
//   ND_standard_surface_surfaceshader    base_color     base        0.8 · 1
//   ND_open_pbr_surface_surfaceshader    base_color     base_weight 0.8 · 1
//   ND_gltf_pbr_surfaceshader            base_color     -           1
//   ND_oren_nayar_diffuse_bsdf           color          weight      0.18 · 1
//   ND_burley_diffuse_bsdf               color          weight      0.18 · 1
//
// The defaults are those the MaterialX nodedefs declare, for an input the
// network does not give. A network's surface is one of these nodes, or
// MaterialX's ND_surface, whose bsdf input connects to one of the two BSDF
// nodes. A color or weight the network connects to another node (a
// texture, a primvar reader) varies over the surface, and has no single
// value at commit: such a material, an OSL shader and any other node take
// the base color of the fallback material, 18% gray, as a material that
// does not translate does.

#pragma once

#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::material {

// The base color of the fallback material, Lambert's BRDF of albedo 0.18:
// the mean reflectance photographers assume of a scene.
inline constexpr float kFallbackBaseColor = 0.18F;

// The base color of the fallback material: kFallbackBaseColor in each
// channel.
inline constexpr device::Color kFallbackColor{
    .rgb = {kFallbackBaseColor, kFallbackBaseColor, kFallbackBaseColor},
};

// The base color of `material`, linear RGB in ACEScg: its surface's color
// input times its weight, or kFallbackBaseColor in each channel when its
// surface is not one of the nodes above or either input is connected.
[[nodiscard]] device::Color BaseColorOf(
    const device::MaterialNetwork& material);

}  // namespace umbra::material

UMBRA_ASSUME_NONNULL_END
