// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light at a place in the world, for tests. The render data give a light as a
// view into arrays that something else holds, such as its transforms. A
// PlacedLight holds the light and those arrays together. A test says what shape
// the light has and where it is, and sets the rest through the `light` member.

#pragma once

#include <initializer_list>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/contract/prim/light.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// A light that stands in one place, white and of intensity 1 until a test
// changes it. A PlacedLight is neither copied nor moved, since its `light`
// points into it.
struct PlacedLight {
  // A light of `shape`, with the transforms `placed`. A light that stands
  // still has one, and a light that moves has one per time of its motion.
  PlacedLight(const contract::prim::Light::Shape& shape,
              std::initializer_list<
                  base::math::Transformd<base::math::Light, base::math::World>>
                  placed)
      : to_world(placed),
        instances{contract::prim::LightInstance{.to_world = to_world,
                                                .primvars = {}}} {
    light.shape = shape;
    light.instances = instances;
  }
  PlacedLight(const PlacedLight&) = delete;
  PlacedLight& operator=(const PlacedLight&) = delete;
  PlacedLight(PlacedLight&&) = delete;
  PlacedLight& operator=(PlacedLight&&) = delete;
  ~PlacedLight() = default;

  // The light's transforms, one per motion sample.
  std::vector<base::math::Transformd<base::math::Light, base::math::World>>
      to_world;
  // The light's one instance, which views `to_world`.
  std::vector<contract::prim::LightInstance> instances;
  // The light. A test may change any of it but its instances.
  contract::prim::Light light;
};

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
