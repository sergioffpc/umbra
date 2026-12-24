// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light that a mesh gives off, when the mesh is itself a lamp, such as a
// neon sign. The scene marks such a mesh with UsdLux's MeshLightAPI, and says
// how bright it is in the same way as for any other light.
// include/umbra/render/frontend/delegate/light.h explains how: the units of
// light, the color temperature, and the size that a light may be divided by.
//
// The render frontend reads this light from the scene, and the devices receive
// it with the mesh. No device renders it. A mesh that emits looks like any
// other mesh, and lights nothing
// (include/umbra/render/backend/light/emitter.h).
//
// The numbers follow the conventions of
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <cstdint>
#include <optional>
#include <tuple>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// Whether how bright a light is gets divided by its size. Without that, a
// larger lamp of the same brightness sends out more light. With it, a lamp
// sends out the same light at any size. The size is:
//
// - the area in the world, in m², for a light with a surface and for each
//   instance of a mesh that emits;
// - a number that depends on how wide the light looks, for a distant light such
//   as the sun (include/umbra/render/frontend/delegate/light.h).
//
// A dome light, the sky, has no size, and ignores this.
enum class Normalization : std::uint8_t {
  // The brightness is as the scene gives it. A larger light sends out more
  // light.
  kUnnormalized,
  // The brightness is divided by the size. A light twice as large looks half as
  // bright, and sends out as much light.
  kNormalized,
};

// The light that the surface of a mesh emits. The members are those that a
// Light has for the same purpose (include/umbra/contract/prim/light.h). Every
// instance of the mesh has the same emission.
struct Emission {
  // How bright the surface is before the exposure and the color.
  base::quantity::Nits<float> intensity{1.0F};
  // How often the intensity is doubled: 0 leaves it, 2 stops give four times
  // the light, and −1 gives half.
  base::quantity::Stops<float> exposure{0.0F};
  // Whether the light is divided by the area of each instance in the world.
  Normalization normalization = Normalization::kUnnormalized;
  // The color of the light, which multiplies it. It becomes a spectrum as light
  // does, and not as the color of a surface
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  base::colorimetry::Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The color temperature, which tints the light: a low one is orange, 6500 K
  // is white, and a high one is blue. It multiplies the color as a spectrum,
  // and is never turned into RGB. None leaves the color alone.
  std::optional<base::quantity::Kelvins<float>> color_temperature;
};

// The members of an emission, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Emission& emission) {
  const auto& [intensity, exposure, normalization, color, color_temperature] =
      emission;
  return std::tie(intensity, exposure, normalization, color, color_temperature);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
