// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lights as a device samples them. This file owns what an emitter is, how
// much light each kind of emitter sends, and what its power is.
//
// An emitter is anything that emits light. The table here holds one emitter for
// each instance of a light: a lamp that a scene shows ten times is ten
// emitters. It holds no mesh that emits, since no device samples one. Host code
// makes the table at each commit, in the device's own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). The hot path only
// reads it (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The four kinds:
//
// - A shape is a sphere, a rect, a disk or a cylinder. Rays meet it and see it.
// - A point is a sphere light shrunk to its center, by UsdLux's treatAsPoint or
//   by a radius of 0. No ray meets it.
// - A distant light is infinitely far, toward its own +Z, as the sun is. It
//   fills a cone of directions, or one direction when its angle is 0.
// - A dome is infinitely far all around, as the sky is.
//
// The last two are the infinite emitters
// (include/umbra/render/backend/light/infinite_lights.h).
//
// The light of a shape. Radiance is how bright a light looks from one
// direction. It is measured in nits
// (include/umbra/render/frontend/delegate/light.h). The scene sets it by
// several numbers, which multiply. A light of intensity 3, with 2 stops of
// exposure and a tilt factor of ½, has 3 · 2² · ½ = 6 nits. The radiance along
// the direction ω, at the wavelength λ, is
//
//   L(λ, ω) = I · 2ᴱ · τ · m / s · C(λ) · K(λ)   on its side, in its cone
//   L(λ, ω) = 0                                  elsewhere
//
// - I is the intensity. A white light of intensity 1 gives a pixel that sees it
//   a luminance Y of 1.
// - E is the exposure, in stops. Each stop doubles the light.
// - τ is the tilt factor, for a lamp whose light depends on how it is mounted
//   (include/umbra/contract/prim/light.h).
// - m is the mean of the IES profile, a measured table of how bright a lamp is
//   in each direction, in candelas. It is 1 for a normalized profile, or
//   without a profile.
// - s is the size. A light of twice the area sends twice the light. A light
//   that normalizes its power divides by its size, and sends as much at any
//   size. A shape's s is its area in the world, in m². Without normalizing, s
//   is 1.
// - C is the spectrum of the color
//   (include/umbra/render/backend/spectrum/uplift.h).
// - K is the tint of the color temperature
//   (include/umbra/render/backend/spectrum/blackbody.h).
//
// The side and the cone. A sphere and a cylinder emit outward. A rect and a
// disk emit toward their own −Z only, and a transform carries that side along,
// even one that mirrors. A cone leaves only the directions near −Z:
//
//               no light on this side
//        ━━━━━━━━━━━━━━━●━━━━━━━━━━━━━━━   a rect, from the side
//                     ╱ │ ╲
//        no light   ╱   │θ_c╲   no light
//                 ╱     ▼     ╲
//                      −Z
//
// The half-angle θ_c is measured in the world, so scaling a light does not open
// its cone. A point emits on every side, and is a spot light with a cone.
// Distant lights and domes have no cone.
//
// The light of the other kinds. They use the same terms:
//
// - A dome sends L from every direction. It ignores normalize, as UsdLux says,
//   so its s is 1.
// - A distant light of half-angle θ > 0 sends L from each direction of its
//   cone. Its s is π sin²θ up to 90°, and (2 − sin²θ) π beyond. Up to 90°, a
//   surface that faces a normalized one receives I · 2ᴱ · τ · m lux.
// - A distant light of angle 0 has no cone to spread over. It holds the light
//   that lands on a surface facing it, in lux: the same product, with s = 1.
// - A point has no area to be bright. It holds an intensity J, the light it
//   sends each way, in candelas. From afar, a sphere of radius r looks like a
//   disk of area π r², so J = L · π r². Normalized, L is divided by the
//   sphere's area 4π r², and J = I · 2ᴱ · τ · m / 4, whatever r is.
//
// Left out. The light spreads an IES profile's mean evenly, and does not follow
// the profile's directions. A rect and a dome emit their color everywhere, and
// not their texture. The render delegate warns of both
// (src/render/frontend/commit/commit_lights.h).
//
// Power. A lit point samples one light at a time, chosen at random. The image
// has the least noise when each light is chosen as often as its share of the
// light that arrives. That share differs from point to point, and is costly to
// find. The share of the light sent out is close, and is one number per light.
// All the light that an emitter sends out is its power Φ, in lumens. For a
// shape, it is the luminance Y of the light before the tint K, times the area A
// in the world, times a factor for the directions:
//
//   Φ = π · Y · A · f
//
// The π adds up every direction in front of the surface. From the side, the
// surface looks narrower, and sends less that way. That is why the sum is π,
// and not the 2π steradians in front. f is the part that the cone lets through:
//
// - sin² θ_c for a rect or a disk, up to 90°, and 1 beyond;
// - (1 − cos θ_c) / 2 for a sphere and a point: the cone's share of all
//   directions. A cylinder uses it too, as an approximation.
//
// For example, a rect of 2 m² and 1 nit without a cone sends 2π, or 6.3 lumens.
// The other kinds have these powers:
//
// - a point: 4π · J · f, as all directions are 4π steradians;
// - a distant light: π R² · E, with E the lux on a surface that faces it. E is
//   π Y sin²θ up to 90°, π Y beyond, and Y for an angle of 0;
// - a dome: 4π R² · π Y. Each square meter of a sphere around the scene
//   receives π Y lux.
//
// An infinite emitter lights an infinite space, so only the light that reaches
// the scene counts. R is the radius of the sphere around the scene. From the
// front, that sphere is a disk of area π R², and its surface has 4π R².
//
// The power sets only how often a light is chosen. Any probability above 0
// gives the same image in the end, with more noise or less. An emitter without
// power is never chosen: it is black, its area is 0, its cone is closed, or it
// is infinite and R is 0, in a scene with no surface. Rays still meet its
// shape, and see black. When no emitter has power, there is none to choose.
//
// Area in the world. A transform may stretch a light. How much it grows a small
// piece of surface depends on the way the piece faces
// (include/umbra/base/math/transform.h). A rect and a disk face one way, so one
// factor is exact. For a sphere and a cylinder, umbra averages the factor over
// kAreaPoints² points. A sphere stretched threefold is then within 0.2% of its
// true area. A light that changes size as it moves takes the mean over its
// motion samples.
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, sections 12.4 and 12.5: the power of a
//   distant light and of an infinite area light, from the scene's bounding
//   sphere.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/light.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/spectrum/blackbody.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::light {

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

// The tag that makes an index or a count one of emitters, in the order of the
// table. Emitter 0 is the first.
struct EmitterTag {
  using Rep = std::uint32_t;
};

// An emitter's position in its table.
using EmitterIndex = base::quantity::Index<EmitterTag>;
// How many emitters there are.
using EmitterCount = base::quantity::Count<EmitterTag>;

// The tag that makes an index or a count one of placements. The table holds the
// placements of one emitter after those of another.
struct PlacementTag {
  using Rep = std::uint32_t;
};

// A placement's position in its table.
using PlacementIndex = base::quantity::Index<PlacementTag>;
// How many placements there are.
using PlacementCount = base::quantity::Count<PlacementTag>;

// The kinds of emitter (see the file's description).
enum class EmitterKind : std::uint8_t {
  // A sphere, a rect, a disk or a cylinder, which rays meet.
  kShape,
  // A point, which no ray meets.
  kPoint,
  // A distant light, infinitely far.
  kDistant,
  // A dome, infinitely far all around.
  kDome,
};

// One instance of a light, as the hot path reads it.
struct Emitter {
  // Its kind.
  EmitterKind kind = EmitterKind::kShape;
  // Its shape, in its own space. A point's is a sphere of radius 0, at its
  // center. A distant light and a dome do not read it.
  LightShape shape;
  // Its color times its terms, linear in ACEScg. It is a radiance, in nits,
  // for a shape, a dome or a distant light of angle above 0. It is an
  // intensity, in candelas, for a point. It is an illuminance, in lux, for a
  // distant light of angle 0. Each channel lies within [0, kBrightest]. It is
  // black for a light that emits nothing.
  base::colorimetry::Color light;
  // The tint of its color temperature.
  spectrum::Blackbody blackbody;
  // The cosine of its cone's half-angle; kNoCone for none.
  float cone_cosine = kNoCone;
  // 1 − cos θ, for a distant light of half-angle θ. It is 0 for a distant light
  // of angle 0, and for every other kind. The difference is kept rather than
  // the cosine, which rounds to 1 for the sun.
  float spread = 0.0F;
  // Where its placements start in the table's placements. It has one placement
  // per motion sample, and the samples are equally spaced over the shutter.
  PlacementIndex first_placement;
  // How many placements it has (see first_placement).
  PlacementCount placements;
  // How large the numbers are that place its surface in the world
  // (include/umbra/base/math/reach.h).
  base::math::Reach reach;
};

// Whether `emitter` is a delta: a light that one direction alone reaches from
// a shaded point (include/umbra/render/backend/density/sampled_density.h). A
// point is one, and so is a distant light of angle 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsDelta(const Emitter& emitter)
    UMBRA_NONBLOCKING {
  return emitter.kind == EmitterKind::kPoint ||
         (emitter.kind == EmitterKind::kDistant && emitter.spread == 0.0F);
}

// Where an emitter is at one time: the transform of its space to the world.
using Placement = base::math::Transformf<base::math::Light, base::math::World>;

// The sphere that holds every surface of the scene, over the whole shutter.
// An infinite emitter's power and its shadow rays depend on it.
struct SceneSphere {
  // Its center, in the world.
  base::math::Pointf<base::math::World> center;
  // R, its radius. It is 0 for a scene with no surface.
  base::quantity::Meters<float> radius{0.0F};
};

// The emitters of a scene: a view of the arrays that a device holds.
struct EmitterTable {
  // Every instance of every light that emits.
  std::span<const Emitter> emitters;
  // The placements of every emitter, one emitter's after another's.
  std::span<const Placement> placements;
  // The running sums of the probabilities of choosing each emitter
  // (include/umbra/render/backend/density/discrete_choice.h). It is empty when
  // no emitter has power.
  std::span<const float> cumulative;
  // The emitters that a ray which leaves the scene may see, by their indices:
  // the domes, and the distant lights of angle above 0.
  std::span<const EmitterIndex> infinite;
  // The sphere around the scene.
  SceneSphere scene;
};

// The arrays an EmitterTable views, filled light by light.
struct EmitterArrays {
  // See EmitterTable.
  std::vector<Emitter> emitters;
  // See EmitterTable.
  std::vector<Placement> placements;
  // The power of each emitter, Φ, in lumens. An infinite emitter's is that of
  // a scene of radius 1 m until FinishEmitters scales it by R².
  std::vector<double> powers;
  // See EmitterTable.
  std::vector<float> cumulative;
  // See EmitterTable.
  std::vector<EmitterIndex> infinite;
  // See EmitterTable.
  SceneSphere scene;

  // Returns the view of every array.
  [[nodiscard]] EmitterTable View() const UMBRA_LIFETIMEBOUND {
    return {
        .emitters = emitters,
        .placements = placements,
        .cumulative = cumulative,
        .infinite = infinite,
        .scene = scene,
    };
  }
};

// Returns the sphere around `box`, which holds every surface of a scene. The
// sphere has radius 0 at the origin for the empty box. Host code.
[[nodiscard]] SceneSphere SphereAround(
    const base::math::Boxf<base::math::World>& box);

// Adds to `arrays` one emitter for each instance of `light`, in their order.
// Adds none for a portal, which emits nothing. Host code.
void AddEmitters(const contract::prim::Light& light, EmitterArrays& arrays);

// Appends the emitters of `from` to those of `into`, as if AddEmitters had
// added the lights of `from` after those of `into`. A device that keeps
// each light's emitters apart joins them so. Host code.
void AppendEmitters(const EmitterArrays& from, EmitterArrays& into);

// Scales the power of the infinite emitters of `arrays` to `scene`. Then
// computes how likely each emitter is to be chosen, in proportion to its
// power. Host code calls it once every light is added.
void FinishEmitters(EmitterArrays& arrays, const SceneSphere& scene);

// Returns the emitter of `table` at `index`. The index is below the number of
// emitters.
UMBRA_HOST_DEVICE [[nodiscard]] inline const Emitter& EmitterAt(
    const EmitterTable& table, EmitterIndex index) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(index.Position() < table.emitters.size(),
                "a choice, or a hit, names an emitter of the table");
  return table.emitters.subspan(index.Position(), 1).front();
}

// Returns where `emitter`, of `table`, is at `time`, a fraction of the
// shutter. Each number of the matrix is linear between the two motion samples
// around `time`. The device's acceleration structures place the shape the
// same way (src/device/cpu/trace.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline Placement PlacementAt(
    const EmitterTable& table, const Emitter& emitter,
    base::quantity::ShutterFraction time) UMBRA_NONBLOCKING {
  const std::span<const Placement> placements = table.placements.subspan(
      emitter.first_placement.Position(), emitter.placements.Value());
  if (placements.size() == 1) {
    return placements.front();
  }
  const float position =
      time.Value() * static_cast<float>(placements.size() - 1);
  const auto floor = static_cast<std::size_t>(position);
  const std::size_t last = placements.size() - 2;
  const std::size_t before = floor < last ? floor : last;
  const std::span<const Placement> about = placements.subspan(before, 2);
  return base::math::Lerp(about.front(), about.back(),
                          position - static_cast<float>(before));
}

// Returns the normal, in the world, of the side that an emitter at `to_world`
// emits from. The shape's normal there is `normal`. A transform that mirrors
// carries a normal to the other side of the surface
// (include/umbra/base/math/transform.h). EmittingSide then turns the normal
// back.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Normalf<base::math::World>
EmittingSide(const Placement& to_world,
             const base::math::Normalf<base::math::Light>& normal)
    UMBRA_NONBLOCKING {
  const base::math::Normalf<base::math::World> image = to_world(normal);
  return base::math::Determinant(to_world) < 0.0F ? -image : image;
}

// Which side of an emitter's shape a ray meets.
enum class EmitterSide : std::uint8_t {
  // The side the emitter emits from: the outside of a sphere or a cylinder,
  // and the side a rect or a disk faces.
  kFront,
  // The other side, which emits nothing.
  kBack,
};

// How the shape of an emitter faces a ray that meets it.
struct EmitterFacing {
  // The normal of the side met, facing the ray.
  base::math::Normalf<base::math::World> normal;
  // The side met.
  EmitterSide side = EmitterSide::kFront;
};

// How the shape of an emitter at `to_world` faces a ray along `direction`
// that meets it where the shape's normal is `normal`. The ray meets the back
// when it goes the way of the emitting side's normal (EmittingSide). Every
// device's trace turns its hit on a light's shape into this.
UMBRA_HOST_DEVICE [[nodiscard]] inline EmitterFacing FacingOf(
    const Placement& to_world,
    const base::math::Normalf<base::math::Light>& normal,
    const base::math::Vectorf<base::math::World>& direction) UMBRA_NONBLOCKING {
  const base::math::Normalf<base::math::World> emitting =
      EmittingSide(to_world, normal);
  return base::math::Dot(emitting, direction) > 0.0F
             ? EmitterFacing{.normal = -emitting, .side = EmitterSide::kBack}
             : EmitterFacing{.normal = emitting, .side = EmitterSide::kFront};
}

// How light leaves a point of an emitter's surface, in the world.
struct Departure {
  // The normal of the side the emitter emits from (EmittingSide).
  base::math::Normalf<base::math::World> normal;
  // Where the light goes.
  base::math::Directionf<base::math::World> toward;
};

// Returns the light of `emitter` at `wavelengths`, whatever its kind: its
// color and its terms, times C(λ) K(λ) of the file's description. It is in
// the emitter's unit per unit of the spectrum of white.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum SpectrumOf(
    const Emitter& emitter, const spectrum::PathWavelengths& wavelengths,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum color = spectrum::Uplift(
      emitter.light, spectrum::SpectralKind::kIlluminant, wavelengths, tables);
  // A blackbody at the white temperature tints by 1, so no tint is computed.
  return emitter.blackbody.temperature == spectrum::kWhiteTemperature
             ? color
             : color * spectrum::TintAt(emitter.blackbody, wavelengths);
}

// Whether `toward` lies within the cone of `emitter`, placed by `to_world`.
// Every direction does for an emitter without a cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsInCone(
    const Emitter& emitter, const Placement& to_world,
    const base::math::Directionf<base::math::World>& toward) UMBRA_NONBLOCKING {
  if (!(emitter.cone_cosine > kNoCone)) {
    return true;
  }
  const base::math::Normalization<base::math::World, float> axis =
      base::math::Normalized(
          to_world(base::math::Vectorf<base::math::Light>(0.0F, 0.0F, -1.0F)));
  return base::math::Cosine(axis.direction, toward) >= emitter.cone_cosine;
}

// Returns L(λ, ω) of the file's description at `wavelengths`. It is the
// radiance that `emitter`, a shape placed by `to_world`, sends from a point as
// `departure` says. It is in nits per unit of the spectrum of white. For a
// point, whose departure's normal is its direction, it is the intensity sent
// that way, in candelas.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum RadianceOf(
    const Emitter& emitter, const Placement& to_world,
    const Departure& departure, const spectrum::PathWavelengths& wavelengths,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (!(base::math::Cosine(departure.normal, departure.toward) > 0.0F) ||
      !IsInCone(emitter, to_world, departure.toward)) {
    return {};
  }
  return SpectrumOf(emitter, wavelengths, tables);
}

// A point of an emitter that a ray met.
struct EmitterHit {
  // The emitter, by its index in the table.
  EmitterIndex emitter;
  // When the ray met it, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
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

}  // namespace umbra::render::backend::light

UMBRA_ASSUME_NONNULL_END
