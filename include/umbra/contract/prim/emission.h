// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light a mesh's surface emits. It is a luminance in nits, which may be
// normalized by the surface's area.
//
// Read in the units and conventions of render data: see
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

// Whether a light's emission is divided by the light's size. Divided, the
// light's power does not change with its size. The size is:
//
// - the world-space area, for an area light or each instance of an emissive
//   mesh;
// - the solid angle, for a distant light.
enum class Normalization : std::uint8_t {
  // The emission is a luminance as given. A larger light emits more power.
  kUnnormalized,
  // The emission is divided by the light's area or solid angle. The light's
  // power stays the same whatever its size.
  kNormalized,
};

// The light a mesh's surface emits, authored by UsdLux's MeshLightAPI. It
// holds what a Light's emission holds. Every instance of the mesh emits
// alike.
struct Emission {
  // The luminance before the color: L = intensity · 2ᴱ, with E the
  // exposure below. See
  // include/umbra/render/frontend/delegate/light.h.
  base::quantity::Nits<float> intensity{1.0F};
  // The power of 2 that scales intensity: +1 stop doubles the light.
  base::quantity::Stops<float> exposure{0.0F};
  // Whether the emission is divided by the world-space area of each
  // instance.
  Normalization normalization = Normalization::kUnnormalized;
  // The color the surface emits, of the illuminant kind
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  base::colorimetry::Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature of a blackbody whose spectrum multiplies the color. The
  // spectrum is normalized so that 6500 K is white. None leaves the color
  // alone. The temperature is never turned into RGB.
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
