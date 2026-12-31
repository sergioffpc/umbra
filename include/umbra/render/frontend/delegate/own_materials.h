// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The two materials that umbra builds itself, for the meshes that have none.
//
// A mesh may name no material, or one that does not translate. It still has to
// look like something. There are two cases:
//
// - The mesh names no material, but has a display color, a color of its own to
//   show it in. It is then matte in that color, by the display color material.
// - Any other is a matte gray that sends back 18% of the light, by the fallback
//   material. Photographers take 18% as the average of a scene.
//
// include/umbra/render/frontend/delegate/material.h explains materials and
// networks.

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

// The fallback material: a matte 18% gray. It is MaterialX's Oren-Nayar node
// with the color 0.18 in ACEScg and the roughness 0, which makes it Lambert's,
// into a surface.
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
