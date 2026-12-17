// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The table of emitters that a device samples. An emitter here is one instance
// of a light with a shape: a sphere, a rect, a disk or a cylinder. The table
// holds each emitter's light and the probability of choosing it. This file owns
// the radiance of a light, and its power.
//
// Host code makes the table. A device runs that code at each commit, and keeps
// the table in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). The hot path reads
// the table and allocates nothing
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Radiance is how bright a light looks from one direction. UsdLux states it in
// nits, and src/delegate/light.h explains its terms. An emitter sends this
// radiance along the direction ω:
//
//   L(λ, ω) = I · 2ᴱ · τ · m / s · C(λ) · K(λ)   on its side, in its cone
//   L(λ, ω) = 0                                  elsewhere
//
// The terms are these:
//
// - I is the light's intensity.
// - E is its exposure. One more stop of exposure doubles the light.
// - τ is the tilt factor of the emitter's instance
//   (include/umbra/device/light.h).
// - m is the mean of the light's IES profile. An IES profile is a measured
//   table of how a lamp spreads its light.
// - s is the light's area in the world when the light normalizes its power.
//   Otherwise s is 1.
// - C is the spectrum of the light's color (include/umbra/spectrum/uplift.h).
// - K is the tint of the light's color temperature
//   (include/umbra/spectrum/blackbody.h).
//
// So a white light of intensity 1 gives a Y of 1 to a pixel that sees it.
//
// The side. A sphere and a cylinder emit outward. A rect and a disk emit toward
// the light's own −Z. The light's transform carries that side along, whether
// the transform mirrors or not.
//
// The cone. A cone limits the light to the directions near −Z. The cone's angle
// is measured in the world, so scaling a light does not open its cone.
//
// What an emitter leaves out. No emitter shapes its light by the directions of
// its IES profile. The emitter spreads the profile's mean evenly, so the light
// keeps its power. m is 1 for a normalized profile. Otherwise m is the mean
// intensity in candelas. A rect does not read its texture either: it emits its
// color everywhere. The render delegate warns of both
// (src/delegate/commit_lights.h).
//
// Power. A shaded point is lit by one light at a time, chosen at random. The
// image has the least noise when each light is chosen as often as its share of
// the light that arrives. That share differs from point to point, and finding
// it costs time. The share of the light sent out is close, and one number per
// light holds it. That number is the power, Φ, in lumens. It is the light's
// radiance added up over its surface and over the directions, ∫∫ L cos θ dω dA.
// An emitter's power is
//
//   Φ = π · Y · A · f
//
// Y is the luminance of the emitter's light, inside the cone and before the
// tint K. A is the area in the world. f is the part of the light that the cone
// lets through:
//
// - For a rect or a disk, f = sin² θ_c for a cone of half-angle θ_c up to 90°.
//   f is 1 beyond 90°.
// - For a sphere, f = (1 − cos θ_c) / 2, the cone's share of all directions. A
//   cylinder uses the same f, as an approximation.
//
// For example, a rect of 2 m² and 1 nit, without a cone, sends out 2π lumens.
//
// The power only sets how often a light is chosen. Any probability above 0
// gives the same image in the end. A better probability gives less noise.
//
// An emitter without power has the probability 0, and is never chosen. Its
// color may be black, its intensity 0, its area 0 or its cone closed. Rays
// still meet its shape, and see black. When no emitter has power, the table has
// nothing to choose.
//
// Area in the world. A transform that scales evenly scales the area by one
// factor. A transform that stretches a sphere makes an ellipsoid, whose area
// has no simple formula. The factor for a small piece of surface depends only
// on the piece's normal (math::AreaScale, in include/umbra/math/transform.h).
// So umbra takes the mean factor at kAreaPoints² points of a sphere or a
// cylinder. For a sphere stretched threefold, the result is within 0.2% of the
// true area. A rect and a disk have one normal, so one point gives their exact
// area. A light that changes size while the shutter is open takes the mean of
// its areas at its motion samples.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/device/light.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/direction.h"
#include "umbra/math/reach.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/blackbody.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::light {

// The number of points along each side of the grid that samples the area of a
// curved light in the world.
inline constexpr std::size_t kAreaPoints = 16;

// The most nits that a channel of an emitter's light holds. The sun has
// 1.6 × 10⁹. A scene may ask for a brighter light. That light then counts as
// this bright, so no product on its way to the film overflows a float.
inline constexpr float kBrightest = 1e20F;

// The cosine that stands for an emitter without a cone. It is below every
// cosine, so no direction falls outside.
inline constexpr float kNoCone = -2.0F;

// One instance of a light with a shape, as the hot path reads it.
struct Emitter {
  // Its shape, in its own space.
  LightShape shape;
  // Its color times I 2ᴱ τ m / s, linear in ACEScg. Each channel lies within
  // [0, kBrightest]. It is black for a light that emits nothing.
  device::Color light;
  // The tint of its color temperature.
  spectrum::Blackbody blackbody;
  // The cosine of its cone's half-angle; kNoCone for none.
  float cone_cosine = kNoCone;
  // Where its placements start in the table's placements. It has one placement
  // per motion sample, and the samples are equally spaced over the shutter.
  std::uint32_t first_placement = 0;
  // How many placements it has (see first_placement).
  std::uint32_t placements = 0;
  // How large the numbers are that place its surface in the world
  // (include/umbra/math/reach.h).
  math::Reach reach;
};

// Where an emitter is at one time: the transform of its space to the world.
using Placement = math::Transformf<math::Light, math::World>;

// The emitters of a scene: a view of the arrays that a device holds.
struct EmitterTable {
  // Every instance of every light with a shape.
  std::span<const Emitter> emitters;
  // The placements of every emitter, one emitter's after another's.
  std::span<const Placement> placements;
  // The running sums of the probabilities of choosing each emitter
  // (include/umbra/sampling/discrete_choice.h). It is empty when no emitter
  // has power.
  std::span<const float> cumulative;
};

// The arrays an EmitterTable views, filled light by light.
struct EmitterArrays {
  // See EmitterTable.
  std::vector<Emitter> emitters;
  // See EmitterTable.
  std::vector<Placement> placements;
  // The power of each emitter, Φ, in lumens.
  std::vector<double> powers;
  // See EmitterTable.
  std::vector<float> cumulative;

  // Returns the view of every array.
  [[nodiscard]] EmitterTable View() const UMBRA_LIFETIMEBOUND {
    return {
        .emitters = emitters,
        .placements = placements,
        .cumulative = cumulative,
    };
  }
};

// Adds to `arrays` one emitter for each instance of `light`, in their order.
// Adds none when `light` has no shape that rays meet. Host code.
void AddEmitters(const device::Light& light, EmitterArrays& arrays);

// Computes how likely each emitter of `arrays` is to be chosen, in proportion
// to its power. Host code calls it once every light is added.
void FinishEmitters(EmitterArrays& arrays);

// Returns the emitter of `table` at `index`. The index is below the number of
// emitters.
UMBRA_HOST_DEVICE [[nodiscard]] inline const Emitter& EmitterAt(
    const EmitterTable& table, std::uint32_t index) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(index < table.emitters.size(),
                "a choice, or a hit, names an emitter of the table");
  return table.emitters.subspan(index, 1).front();
}

// Returns where `emitter`, of `table`, is at `time`. The time runs from 0 when
// the shutter opens to 1 when it closes. Each number of the matrix is linear
// between the two motion samples around `time`. The device's acceleration
// structures place the shape the same way (src/device/cpu/trace.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline Placement PlacementAt(
    const EmitterTable& table, const Emitter& emitter,
    float time) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(math::IsWithinUnit(time), "a ray is cast within the shutter");
  const std::span<const Placement> placements =
      table.placements.subspan(emitter.first_placement, emitter.placements);
  if (placements.size() == 1) {
    return placements.front();
  }
  const float position = time * static_cast<float>(placements.size() - 1);
  const auto floor = static_cast<std::size_t>(position);
  const std::size_t last = placements.size() - 2;
  const std::size_t before = floor < last ? floor : last;
  const std::span<const Placement> about = placements.subspan(before, 2);
  return math::Lerp(about.front(), about.back(),
                    position - static_cast<float>(before));
}

// Returns the normal, in the world, of the side that an emitter at `to_world`
// emits from. The shape's normal there is `normal`. A transform that mirrors
// carries a normal to the other side of the surface
// (include/umbra/math/transform.h). EmittingSide then turns the normal back.
UMBRA_HOST_DEVICE [[nodiscard]] inline math::Normalf<math::World> EmittingSide(
    const Placement& to_world,
    const math::Normalf<math::Light>& normal) UMBRA_NONBLOCKING {
  const math::Normalf<math::World> image = to_world(normal);
  return math::Determinant(to_world) < 0.0F ? -image : image;
}

// How light leaves a point of an emitter's surface, in the world.
struct Departure {
  // The normal of the side the emitter emits from (EmittingSide).
  math::Normalf<math::World> normal;
  // Where the light goes.
  math::Directionf<math::World> toward;
};

// Returns L(λ, ω) of the file's description at `wavelengths`. It is the
// radiance that `emitter`, placed by `to_world`, sends from a point as
// `departure` says. It is in nits per unit of the spectrum of white.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum RadianceOf(
    const Emitter& emitter, const Placement& to_world,
    const Departure& departure, const spectrum::PathWavelengths& wavelengths,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (!(math::Cosine(departure.normal, departure.toward) > 0.0F)) {
    return {};
  }
  if (emitter.cone_cosine > kNoCone) {
    const math::Normalization<math::World, float> axis = math::Normalized(
        to_world(math::Vectorf<math::Light>(0.0F, 0.0F, -1.0F)));
    if (!(math::Cosine(axis.direction, departure.toward) >=
          emitter.cone_cosine)) {
      return {};
    }
  }
  const spectrum::SampledSpectrum color = spectrum::Uplift(
      emitter.light, spectrum::SpectralKind::kIlluminant, wavelengths, tables);
  return emitter.blackbody.temperature == spectrum::kWhiteTemperature
             ? color
             : color * spectrum::TintAt(emitter.blackbody, wavelengths);
}

// A point of an emitter that a ray met.
struct EmitterHit {
  // The emitter, by its index in the table.
  std::uint32_t emitter = 0;
  // When the ray met it, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
  // How the light leaves that point, toward where the ray came from.
  Departure departure;
};

// Returns the radiance that the emitter named by `hit`, of `table`, sends
// toward the ray that met it, at `wavelengths`. This is how a camera sees a
// light.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum EmissionOf(
    const EmitterTable& table, const EmitterHit& hit,
    const spectrum::PathWavelengths& wavelengths,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const Emitter& emitter = EmitterAt(table, hit.emitter);
  return RadianceOf(emitter, PlacementAt(table, emitter, hit.time),
                    hit.departure, wavelengths, tables);
}

}  // namespace umbra::light

UMBRA_ASSUME_NONNULL_END
