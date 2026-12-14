// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules the content of a prim of the kinds replaced whole keeps: a
// material network, a light, a camera and a texture.

#pragma once

#include "check_result.h"
#include "check_state.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::internal {

// Checks a material added or updated: its surface output and every
// connection come from one of its nodes, and every texture it reads is
// held.
Checked CheckMaterial(const MaterialNetwork& material,
                      const Textures& textures);

// Checks a light added or updated: its texture held, instances without
// primvars, its IES profile, one tilt factor per instance (see
// src/delegate/ies_tilt.h), and its instances. Its portals are checked by
// CheckHeldPortals once every light is recorded, since the record that
// says a light is a portal may be written after the dome's.
Checked CheckLight(const Light& light, const Textures& textures);

// Checks a camera added or updated: a transform per motion sample, at
// least one, aligned.
Checked CheckCamera(const Camera& camera);

// Checks a texture added: an absolute file, with a color space.
Checked CheckTexture(const Texture& texture);

}  // namespace umbra::device::internal

UMBRA_ASSUME_NONNULL_END
