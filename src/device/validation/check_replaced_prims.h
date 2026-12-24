// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules for the prims that a change set always gives whole: materials,
// lights, cameras and textures. A material, a light or a camera that changes is
// replaced by a new one, and a texture never changes
// (include/umbra/contract/prim/change_set.h). So each rule looks at the new
// prim alone, and never at what it was before. Only a prototype is updated in
// part (src/device/validation/check_prototype.h).
//
// Two of these kinds read another one: a material or a light may read textures.
// Their rules take the textures held, to make sure that each one read is there.

#pragma once

#include "check_result.h"
#include "check_state.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

// Checks a material added or updated. A material is a network of nodes. Each
// node computes something, and may take its inputs from the outputs of other
// nodes (include/umbra/contract/prim/material_network.h). The rules are:
//
// - the output that gives the surface is that of a node of the material;
// - every input taken from a node is taken from a node of the material;
// - every texture that a node reads is held;
// - every array of numbers that a node takes is aligned.
Checked CheckMaterial(const contract::prim::MaterialNetwork& material,
                      const Textures& textures);

// Checks a light added or updated:
//
// - its texture, if it has one, is held;
// - its instances have no primvars;
// - its IES profile, if it has one, has an intensity for each pair of angles.
//   An IES profile is a table of how bright a lamp is in each direction
//   (include/umbra/contract/prim/light.h);
// - it has one tilt factor per instance. A tilt factor scales the light of a
//   lamp by the angle that the lamp is mounted at
//   (include/umbra/render/frontend/ies/ies_tilt.h);
// - it has at least one instance, and each has a transform;
// - every array of numbers is aligned.
//
// CheckLight does not check the portals of a dome light. A dome light may come
// before its portals in the change set, when nothing yet says that they are
// portals. CheckHeldPortals checks them once every light is recorded
// (src/device/validation/change_set_check.cc).
Checked CheckLight(const contract::prim::Light& light,
                   const Textures& textures);

// Checks a camera added or updated. It has at least one transform, and its
// transforms are aligned. There is one per motion sample.
Checked CheckCamera(const contract::prim::Camera& camera);

// Checks a texture added. The path of its file is absolute, so that every
// device opens the same file. It has a color space, which says what color the
// numbers in the file stand for (include/umbra/base/bridge/ocio/ocio.h).
Checked CheckTexture(const contract::prim::Texture& texture);

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
