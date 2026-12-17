// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light of the render data, with the arrays it points to, for tests. A
// test says where the light is. It sets the rest through the `light` member.

#pragma once

#include <initializer_list>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/light.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// A light of one instance, white and of intensity 1 until a test changes
// it. A PlacedLight is neither copied nor moved, since its `light` points
// into it.
struct PlacedLight {
  // A light of `shape`, with the transforms `placed`, one per motion sample.
  PlacedLight(
      const device::Light::Shape& shape,
      std::initializer_list<math::Transformd<math::Light, math::World>> placed)
      : to_world(placed),
        instances{device::LightInstance{.to_world = to_world, .primvars = {}}} {
    light.shape = shape;
    light.instances = instances;
  }
  PlacedLight(const PlacedLight&) = delete;
  PlacedLight& operator=(const PlacedLight&) = delete;
  PlacedLight(PlacedLight&&) = delete;
  PlacedLight& operator=(PlacedLight&&) = delete;
  ~PlacedLight() = default;

  // The light's transforms, one per motion sample.
  std::vector<math::Transformd<math::Light, math::World>> to_world;
  // The light's one instance, which views `to_world`.
  std::vector<device::LightInstance> instances;
  // The light. A test may change any of it but its instances.
  device::Light light;
};

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
