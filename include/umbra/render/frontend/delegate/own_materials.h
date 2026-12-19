// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's own materials: the networks umbra builds for a prim that binds no
// material, or whose material does not translate. They are the fallback
// material and the display color material. The display color that the
// second reads is converted into ACEScg.
// include/umbra/render/frontend/delegate/material.h says what a material and a
// BSDF are.

#pragma once

#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The primvar that holds a prim's display color. It is a color3f per prim,
// face or vertex, in the color space that its colorSpace metadata names.
inline constexpr std::string_view kDisplayColor = "displayColor";

// The names of umbra's own materials are their keys in the ledger. No prim
// path can be one, since a path starts with '/'.
//
// The key of the fallback material (see FallbackMaterial).
inline constexpr std::string_view kFallbackMaterial = "fallback";
// The key of the display color material (see DisplayColorMaterial).
inline constexpr std::string_view kDisplayColorMaterial = "displayColor";

// The fallback material: an 18% gray diffuse. It is Lambert's BRDF of
// albedo 0.18 in ACEScg, as MaterialX's Oren-Nayar at roughness 0, into a
// surface.
[[nodiscard]] scene::MaterialNetwork FallbackMaterial();

// The material of meshes that bind none and have a display color. It is a
// UsdPreviewSurface whose diffuseColor is their displayColor primvar. A
// mesh without the primvar gets 18% gray. The primvar is converted into
// ACEScg at the mesh's sync (see ConvertDisplayColor).
[[nodiscard]] scene::MaterialNetwork DisplayColorMaterial();

// Converts the displayColor of `primvars`, if any, into ACEScg.
// `primvars` are those of the prim at `prim_id`. The color converts from
// the color space Hydra gives it, or kDefaultColorSpace when there is none.
// A displayColor that does not convert is dropped, with a warning.
void ConvertDisplayColor(pxr::HdSceneDelegate& delegate,
                         const pxr::SdfPath& prim_id,
                         std::vector<scene::Primvar>& primvars);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
