// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light's parameters as the GPU's programs read them, and how they are
// made from the light a commit hands over. A program can read neither a
// std::variant nor a span of the host's memory, so the light is flattened
// into one plain record, the same for every shape, with a field for what any
// shape has; light.h uploads it. Host code that needs neither CUDA nor OptiX.

#pragma once

#include <array>
#include <cstdint>
#include <numbers>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The texture id of a light that has no texture: the largest id, which no
// texture has.
inline constexpr std::uint32_t kNoTexture = ~std::uint32_t{0};

// A light's parameters, in a GPU's memory: device::Light without its
// variant and spans, in plain fields a program can read, each in one unit
// whatever the shape. See device::Light (include/umbra/device/light.h) for
// each field's meaning.
struct LightRecord {
  // The index of its shape in device::Light::Shape.
  std::uint32_t shape = 0;
  // The texture of a rect or a dome, or kNoTexture.
  std::uint32_t texture = kNoTexture;
  // Whether its emission is divided by its area, or a distant light's by
  // its solid angle.
  device::Normalization normalization = device::Normalization::kUnnormalized;
  // How a dome's texture maps onto directions; unused by other shapes.
  device::DomeTextureFormat dome_format = device::DomeTextureFormat::kAutomatic;
  // The radius of a sphere or a disk, the width and height of a
  // rect or a portal, the length and radius of a cylinder. A size the shape
  // lacks is 0: both are for a distant light and a dome.
  std::array<core::Meters<float>, 2> size{};
  // The diameter of the disk a distant light subtends; 0 for every other
  // shape.
  core::Radians<float> angular_diameter{0.0F};
  // Its luminance before its color and exposure, in nits.
  float intensity = 1.0F;
  // The power of 2 that scales its intensity, in stops.
  float exposure = 0.0F;
  // The color it emits, in ACEScg.
  std::array<float, 3> color{};
  // The temperature of the blackbody that multiplies its color, in kelvin;
  // 0 for none.
  float color_temperature = 0.0F;
  // The half-angle of its cone around its -Z axis; π for no cone.
  core::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The number of its placements.
  std::uint32_t instance_count = 0;
  // A dome's orientation, as RowsOf gives it.
  std::array<float, 12> orientation{};
};
// A program reads it as the host writes it.
static_assert(sizeof(LightRecord) == 104);

// The record of `light`. A color temperature that is not given becomes 0.
[[nodiscard]] LightRecord RecordOf(const device::Light& light);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
