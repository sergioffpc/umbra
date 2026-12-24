// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The base color of a material: the color that umbra shades its surfaces in.
//
// What it is. The base color says how much of the light that reaches a matte
// surface the surface sends back
// (include/umbra/render/backend/material/lambert.h). That share is called the
// albedo (include/umbra/render/frontend/delegate/material.h). It has one number
// for red, one for green and one for blue, each within [0, 1] for a physical
// material. For example, (0.63, 0.065, 0.05) is a red: it sends back 63% of the
// red light, and about 6% of the rest. The denoiser reads the same color as the
// albedo of an image (include/umbra/coordinator/image/denoiser.h).
//
// Where it comes from. A material reaches umbra as a network of nodes. Each
// node has named inputs, and an input holds a value or takes the output of
// another node (include/umbra/render/frontend/delegate/material.h). One node of
// the network describes the surface. The devices do not run the network. They
// need one color, so this file reads it from that node.
//
// Nodes do not agree on a name for the color. Some also have a weight: a number
// that the color is multiplied by. These are the nodes that umbra reads:
//
//   shader node                          color input    weight      default
//   ND_UsdPreviewSurface_surfaceshader   diffuseColor   -           0.18
//   ND_standard_surface_surfaceshader    base_color     base        0.8 · 1
//   ND_open_pbr_surface_surfaceshader    base_color     base_weight 0.8 · 1
//   ND_gltf_pbr_surfaceshader            base_color     -           1
//   ND_oren_nayar_diffuse_bsdf           color          weight      0.18 · 1
//   ND_burley_diffuse_bsdf               color          weight      0.18 · 1
//
// For example, a standard surface with the base_color (1, 0.5, 0) and the base
// 0.5 has the base color (0.5, 0.25, 0).
//
// The last column stands for an input that the network does not give: the
// default color, the same in each channel, times the default weight. The
// defaults are those that the MaterialX nodedefs, the declarations of the
// nodes, give.
//
// The surface may also be MaterialX's ND_surface. That node has no color. Its
// bsdf input connects to a node that does, usually one of the last two of the
// table.
//
// Materials without one color. The base color is 18% gray, the color of the
// fallback material (include/umbra/render/frontend/delegate/own_materials.h),
// in these cases:
//
// - The color or the weight comes from another node, such as an image or a
//   value stored on the mesh. It then varies over the surface, and no single
//   color stands for it.
// - The surface is an OSL shader, or a node outside the table.
// - The network has no surface node, or its ND_surface connects to no BSDF.
// - The color or the weight holds a value of the wrong type.
// - The material does not translate, so its prims have the fallback material
//   itself.
//
// When it is read. This is host code: it runs on the CPU, for GPU devices too.
// It runs in a commit, the step that brings the scene's changes to a device,
// and not while the device renders. Each device keeps the colors in a table. As
// it renders, it looks up the color of the surface that a ray hits, by the
// surface's material id.

#pragma once

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::material {

// The base color of the fallback material, in each channel. The fallback
// material is a matte surface that sends back 18% of the light. Photographers
// assume that a scene sends back that much on average.
inline constexpr float kFallbackBaseColor = 0.18F;

// The base color of the fallback material as a color: kFallbackBaseColor in
// each channel.
inline constexpr base::colorimetry::Color kFallbackColor{
    .rgb = {kFallbackBaseColor, kFallbackBaseColor, kFallbackBaseColor},
};

// Returns the base color of `material`, as linear RGB in ACEScg
// (include/umbra/base/colorimetry/colorimetry.h). It is the surface's color
// input times its weight input, and is not clamped to [0, 1]. It is
// kFallbackColor when the surface has no single color, as the file's
// description lists.
[[nodiscard]] base::colorimetry::Color BaseColorOf(
    const contract::prim::MaterialNetwork& material);

}  // namespace umbra::render::backend::material

UMBRA_ASSUME_NONNULL_END
