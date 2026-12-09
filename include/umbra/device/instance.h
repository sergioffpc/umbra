// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An instance: a placement of a prototype or of a light.
//
// Read in the units and conventions of render data: see
// include/umbra/device/render_data.h.

#pragma once

#include <Imath/ImathMatrix.h>

#include <span>
#include <tuple>

#include "umbra/core/safety.h"
#include "umbra/device/primvar.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// A placement of a prototype or of a light. Every light lights it, and it
// casts shadows from every light (docs/adr/0009-lights-light-everything.md).
struct Instance {
  // The object-to-world transform, one per motion sample: more than one only
  // when it moves.
  std::span<const Imath::M44d> object_to_world;
  // Its own primvars, constant, one value each: they take the place of the
  // prototype's of the same name.
  std::span<const Primvar> primvars;
};

// The members of an instance, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Instance& instance) {
  const auto& [object_to_world, primvars] = instance;
  return std::tie(object_to_world, primvars);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
