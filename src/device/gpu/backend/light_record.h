// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light's parameters as the GPU's programs read them, and how they are made
// from the light that a commit hands over.
//
// The commit gives a light in C++ types: a std::variant for its shape, spans of
// the host's memory, a std::optional for its color temperature. A program on
// the GPU can read none of them. So the light is flattened into one plain
// record of numbers, the same for every shape. The record has a field for all
// that any shape has, and a shape leaves alone the fields that are not its own.
//
// light.h uploads the record. This file is host code that needs neither CUDA
// nor OptiX.

#pragma once

#include <array>
#include <cstdint>
#include <numbers>
#include <type_traits>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The texture id of a light that has no texture. It is the largest id,
// which no texture has.
inline constexpr std::uint32_t kNoTexture = ~std::uint32_t{0};

// Whether a blackbody tints a light's color. A program reads no
// std::optional. So the record says in this field whether its color
// temperature holds one, and no temperature stands for none.
enum class Tint : std::uint8_t {
  // The light shows its color alone. The record's color temperature is not
  // read.
  kNone,
  // A blackbody of the record's color temperature multiplies the color.
  kBlackbody,
};

// A light's parameters, in a GPU's memory. It is contract::prim::Light without
// its variant and spans, in plain fields that a program can read. Each field
// has one unit, whatever the shape. See contract::prim::Light
// (include/umbra/contract/prim/light.h) for each field's meaning.
struct LightRecord {
  // The index of the light's shape in contract::prim::Light::Shape.
  std::uint32_t shape = 0;
  // The texture of a rect or a dome, or kNoTexture.
  std::uint32_t texture = kNoTexture;
  // Whether the emission is divided by the light's area. A distant light's
  // emission is divided by its solid angle instead.
  contract::prim::Normalization normalization =
      contract::prim::Normalization::kUnnormalized;
  // How a dome's texture maps onto directions. Other shapes leave it
  // unused.
  contract::prim::DomeTextureFormat dome_format =
      contract::prim::DomeTextureFormat::kAutomatic;
  // Whether `color_temperature` holds the light's temperature.
  Tint tint = Tint::kNone;
  // The light's two sizes:
  // - a sphere or a disk: the radius, then 0;
  // - a rect or a portal: the width, then the height;
  // - a cylinder: the length, then the radius;
  // - a distant light or a dome: 0 and 0.
  std::array<base::quantity::Meters<float>, 2> size{};
  // The angular diameter of the disk that a distant light subtends. It is
  // 0 for every other shape.
  base::quantity::Radians<float> angular_diameter{0.0F};
  // The luminance before the color and the exposure.
  base::quantity::Nits<float> intensity{1.0F};
  // The power of 2 that scales the intensity.
  base::quantity::Stops<float> exposure{0.0F};
  // The color the light emits.
  base::colorimetry::Color color;
  // The temperature of the blackbody that multiplies the color. It is read
  // only when `tint` is kBlackbody.
  base::quantity::Kelvins<float> color_temperature;
  // The half-angle of the light's cone around its -Z axis, or π for no
  // cone.
  base::quantity::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The count of the light's placements.
  std::uint32_t instance_count = 0;
  // A dome's orientation, as RowsOf gives it.
  std::array<float, 12> orientation{};
};
// A program reads the record as the host writes it. The tint lies in the
// padding after the dome's format, so the record keeps its size.
static_assert(sizeof(LightRecord) == 104);
static_assert(std::is_trivially_copyable_v<LightRecord>);

// Makes the record of `light`. A light without a color temperature gets a
// tint of kNone.
[[nodiscard]] LightRecord RecordOf(const contract::prim::Light& light);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
