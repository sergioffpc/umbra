// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules that the content of a prim replaced whole keeps. These prims are
// material networks, lights, cameras and textures.

#pragma once

#include "check_result.h"
#include "check_state.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

// Checks a material added or updated. Its surface output and every
// connection come from one of its nodes. Every texture it reads is held.
Checked CheckMaterial(const contract::prim::MaterialNetwork& material,
                      const Textures& textures);

// Checks a light added or updated:
//
// - its texture is held;
// - its instances have no primvars;
// - its IES profile is consistent;
// - it has one tilt factor per instance
//   (include/umbra/render/frontend/ies/ies_tilt.h);
// - its instances are valid.
//
// CheckHeldPortals checks the light's portals once every light is recorded.
// The record that says a light is a portal may be written after the dome's.
Checked CheckLight(const contract::prim::Light& light,
                   const Textures& textures);

// Checks a camera added or updated. It has a transform per motion sample, at
// least one, and aligned.
Checked CheckCamera(const contract::prim::Camera& camera);

// Checks a texture added. Its file is absolute, and it has a color space.
Checked CheckTexture(const contract::prim::Texture& texture);

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
