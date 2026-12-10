// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's own materials, the networks it builds for a prim whose material
// does not translate or that binds none: the fallback material and the
// display color material, with the display color it reads converted into
// ACEScg. What a material and a BSDF are: see src/delegate/material.h.

#pragma once

#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <string_view>
#include <vector>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The primvar a prim's display color is: a color3f per prim, face or
// vertex, in the color space its colorSpace metadata names.
inline constexpr std::string_view kDisplayColor = "displayColor";

// The names of umbra's own materials, which no prim path can be, since a
// path starts with '/': the keys they are held by in the ledger.
// The key of the fallback material (see FallbackMaterial).
inline constexpr std::string_view kFallbackMaterial = "fallback";
// The key of the display color material (see DisplayColorMaterial).
inline constexpr std::string_view kDisplayColorMaterial = "displayColor";

// The fallback material: an 18% gray diffuse, Lambert's BRDF of albedo
// 0.18 in ACEScg (MaterialX's Oren-Nayar at roughness 0) into a surface.
[[nodiscard]] host::MaterialNetwork FallbackMaterial();

// The material of meshes without one that have a display color: a
// UsdPreviewSurface whose diffuseColor is their displayColor primvar, 18%
// gray where it has none. The primvar is converted into ACEScg at the
// mesh's sync (see ConvertDisplayColor).
[[nodiscard]] host::MaterialNetwork DisplayColorMaterial();

// Converts the displayColor of `primvars`, those of the prim at `prim_id`,
// if any, into ACEScg from the color space Hydra gives it,
// kDefaultColorSpace when none; drops it, with a warning, when it does not
// convert.
void ConvertDisplayColor(pxr::HdSceneDelegate& delegate,
                         const pxr::SdfPath& prim_id,
                         std::vector<host::Primvar>& primvars);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
