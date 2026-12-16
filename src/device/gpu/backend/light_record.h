// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light's parameters as the GPU's programs read them, and how they are
// made from the light that a commit hands over. A program can read neither
// a std::variant nor a span of the host's memory. The light is thus
// flattened into one plain record, the same for every shape. The record has
// a field for what any shape has. light.h uploads it. This file is host
// code that needs neither CUDA nor OptiX.

#pragma once

#include <array>
#include <cstdint>
#include <numbers>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The texture id of a light that has no texture. It is the largest id,
// which no texture has.
inline constexpr std::uint32_t kNoTexture = ~std::uint32_t{0};

// A light's parameters, in a GPU's memory. It is device::Light without its
// variant and spans, in plain fields that a program can read. Each field
// has one unit, whatever the shape. See device::Light
// (include/umbra/device/light.h) for each field's meaning.
struct LightRecord {
  // The index of the light's shape in device::Light::Shape.
  std::uint32_t shape = 0;
  // The texture of a rect or a dome, or kNoTexture.
  std::uint32_t texture = kNoTexture;
  // Whether the emission is divided by the light's area. A distant light's
  // emission is divided by its solid angle instead.
  device::Normalization normalization = device::Normalization::kUnnormalized;
  // How a dome's texture maps onto directions. Other shapes leave it
  // unused.
  device::DomeTextureFormat dome_format = device::DomeTextureFormat::kAutomatic;
  // The light's two sizes:
  // - a sphere or a disk: the radius, then 0;
  // - a rect or a portal: the width, then the height;
  // - a cylinder: the length, then the radius;
  // - a distant light or a dome: 0 and 0.
  std::array<core::Meters<float>, 2> size{};
  // The angular diameter of the disk that a distant light subtends. It is
  // 0 for every other shape.
  core::Radians<float> angular_diameter{0.0F};
  // The luminance before the color and the exposure, in nits.
  float intensity = 1.0F;
  // The power of 2 that scales the intensity, in stops.
  float exposure = 0.0F;
  // The color the light emits, in ACEScg.
  std::array<float, 3> color{};
  // The temperature of the blackbody that multiplies the color, in kelvin,
  // or 0 for none.
  float color_temperature = 0.0F;
  // The half-angle of the light's cone around its -Z axis, or π for no
  // cone.
  core::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The count of the light's placements.
  std::uint32_t instance_count = 0;
  // A dome's orientation, as RowsOf gives it.
  std::array<float, 12> orientation{};
};
// A program reads the record as the host writes it.
static_assert(sizeof(LightRecord) == 104);

// Makes the record of `light`. A color temperature that is not given
// becomes 0.
[[nodiscard]] LightRecord RecordOf(const device::Light& light);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
