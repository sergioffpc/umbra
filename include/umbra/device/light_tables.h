// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tables of the lights a device lights its first hits with
// (include/umbra/device/direct_light.h): what each light emits, by light
// id, and the motion samples of its instances. Host code: a device makes a
// light's HeldEmission as it commits the light, and lays out the tables of
// every light it holds at the end of each commit, which it renders from in
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// Of the UsdLux parameters (src/delegate/light.h), a HeldEmission takes
// those that do not depend on where the light is: the luminance
// intensity · 2ᴱ · color, the cone's cosine, and, for a distant light, its
// normalization, which depends only on its angle. A distant light of
// angular diameter α has the half-angle θ_max = α/2, clamped to [0, π]; it
// gives a surface facing it the illuminance π L sin²θ_max when θ_max ≤ π/2,
// (2 − sin²θ_max) π L beyond, so normalizing divides L by that factor,
// which makes its intensity the illuminance, in lux. When θ_max is 0, its
// intensity is that illuminance, normalized or not. An area light's
// normalization divides by its world area, which its transform sets at each
// time: the integrator computes it as it samples.

#ifndef UMBRA_DEVICE_LIGHT_TABLES_H_
#define UMBRA_DEVICE_LIGHT_TABLES_H_

#include <Imath/ImathMatrix.h>

#include <cstdint>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device holds of a light for the tables: its emission, and the
// motion samples of each of its instances, light-to-world.
struct HeldEmission {
  // Its first_instance and instance_count are set as the tables are laid
  // out.
  LightEmission emission;
  // A LightInstance per instance, its `first` into `keys`.
  std::vector<LightInstance> instances;
  std::vector<Imath::M44f> keys;
};

// The emission of `light`, with the motion samples of its instances.
[[nodiscard]] HeldEmission HeldEmissionOf(const Light& light);

// The tables of every light a device holds.
struct LightTables {
  // By light id: kNone for an id no light holds.
  std::vector<LightEmission> lights;
  std::vector<LightInstance> instances;
  std::vector<Imath::M44f> keys;

  // Views of them, which live while they do and are not changed.
  [[nodiscard]] SceneLights View() const;
};

// Lays out tables for the light ids below `count`, empty, each kNone.
void ResetTables(LightTables& tables, std::uint32_t count);

// Adds `held`, the light of id `light`, below the count of the last
// ResetTables, to `tables`.
void AddToTables(LightId light, const HeldEmission& held, LightTables& tables);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_LIGHT_TABLES_H_
