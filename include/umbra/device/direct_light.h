// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The direct light the placeholder integrator shades a first hit with: the
// radiance that leaves a diffuse surface towards the camera after one
// bounce of the light the Lights emit, each light sampled once per sample,
// with a shadow ray towards it. These functions are single-source and on
// the hot path, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). See
// src/delegate/light.h for the units of light: radiance, irradiance and
// how UsdLux states a light's emission.
//
// The reflection equation. The radiance L_o that leaves a point x of a
// surface towards a direction ω_o is the radiance arriving from every
// direction ω_i of the hemisphere above it, weighted by the surface's
// BRDF f (bidirectional reflectance distribution function, in 1/sr: the
// fraction of the irradiance from ω_i reflected per solid angle towards
// ω_o) and by the cosine of its angle θ_x with the normal n_x, which
// spreads a beam over a larger area as it tilts:
//
//   L_o(x, ω_o) = ∫ f(x, ω_i, ω_o) L_i(x, ω_i) cos θ_x dω_i.
//
// Direct light counts in L_i only the light that reaches x straight from
// an emitter, not what other surfaces reflect: one bounce. The integrand
// is then zero wherever ω_i does not point at a light, so rather than
// sampling directions blindly, the estimate samples the lights themselves,
// one point or direction on each per sample (next event estimation), and
// asks whether anything blocks the segment between them, a shadow ray: the
// visibility V is 1 when nothing does, 0 when something does.
//
// The surface is Lambertian: it reflects equally in every direction,
// f = ρ/π, ρ its base color, the albedo (include/umbra/device/base_color.h).
// The 1/π makes a white surface, ρ = 1, reflect all it receives: its
// reflected radiance ρ E / π, integrated as ∫ L cos θ dω over the
// hemisphere, a factor π, gives back the irradiance E.
//
// Area lights. A light with a shape (sphere, rect, disk, cylinder) is
// sampled by a point y on its surface, chosen uniformly by area in its own
// space, with density 1/A_l over the shape's area A_l there. The integral
// over directions becomes an integral over the light's surface by the
// change of measure dω_i = cos θ_y dA_w / d², d the distance from x to y
// and θ_y the angle between the light's normal at y and the segment: a
// patch of area dA_w seen from x spans less solid angle as it turns away
// or recedes. The light's transform, an affine map with linear part A,
// stretches its surface: by Nanson's formula, a patch of area dA_l and unit
// normal n_l in the light's space becomes a patch of area
// dA_w = |n_l · cof(A)| dA_l in the world, cof(A) the cofactor matrix, which
// also gives the world normal's direction (include/umbra/device/
// transforms.h). With J = |n_l · cof(A)| the stretch at y, the density of y
// per world area is 1/(A_l J), and the estimate of one light is
//
//   (ρ/π) L_e(y → x) V(x, y) cos θ_x cos θ_y A_l J / d².
//
// A sphere is sampled over its whole surface, its far half included, which
// emits nothing towards x: that is unbiased, but noisier than sampling the
// cone it subtends, which it leaves out for simplicity.
//
// What a light emits towards x. UsdLux's luminance, intensity · 2ᴱ · color
// (src/delegate/light.h), is the radiance of every point of the light's
// surface, divided by the light's world area when it is normalized. It
// emits only outwards: out of a sphere or a cylinder, towards -Z from a
// rect or a disk; and only within its cone, the half-angle around its -Z
// axis beyond which it emits nothing. Both are tested in the light's own
// space, on the emitted direction carried there by A⁻¹, which keeps which
// side of the surface a direction leaves from. The world area A_w of a
// rect or a disk is its area times the stretch of its plane, exact; that
// of a sphere and a cylinder averages the stretch of their axes' planes,
// exact for a transform that scales equally along every axis.
//
// The distant light. A light infinitely far, such as the sun, subtends a
// cone of half-angle θ_max around its +Z axis; within it, its radiance is
// uniform. It is sampled by a direction in that cone, uniform by solid
// angle, of density 1/(2π (1 − cos θ_max)), the cone's solid angle. When
// θ_max is 0, the light is a single direction, a delta: its intensity is
// then the illuminance E it gives a surface facing it, and the estimate is
// (ρ/π) E cos θ_x V, with no sampling.
//
// The dome. The environment around the scene, of uniform radiance L, is
// sampled by a direction of the hemisphere above x drawn with density
// cos θ_x / π: (ρ/π) L cos θ_x V / (cos θ_x / π) = ρ L V. The cosine
// cancels, so every sample weighs the same.
//
// Seen directly. A camera ray that meets a light's shape sees what that
// light emits back along it; one that meets nothing sees the domes, and
// any distant light whose cone holds its direction.
//
// What it does not shade with. It transports RGB, so it leaves out what
// needs more than a color: a light's color temperature, a blackbody's
// spectrum (docs/adr/0007-spectral-rendering-from-acescg.md), its IES
// profile and tilt factor, and the textures of a rect light or a dome,
// which it renders with their colors alone.
//
// The shadow ray. It leaves from x pushed off the surface along its normal
// by a small distance that grows with x's distance from the origin, as
// float's spacing does, so that it does not meet the surface it leaves
// from through rounding; towards a point on a light it stops just short of
// it, so that it does not meet the light itself.
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", SIGGRAPH 1986,
//   doi:10.1145/15922.15902; the equation that the reflection equation is
//   one bounce of.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
//   Rendering: From Theory to Implementation", 4th edition, MIT Press,
//   2023, https://pbr-book.org/4ed; sections 4.5 (the change from solid
//   angle to area), 12.1 (sampling lights) and A.5 (sampling shapes, the
//   cosine-weighted hemisphere and the uniform cone).
// - Peter Shirley and Kenneth Chiu, "A Low Distortion Map Between Disk and
//   Square", Journal of Graphics Tools 2(3), 1997,
//   doi:10.1080/10867651.1997.10487479; the concentric map.
// - Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew
//   Kensler, Max Liani and Ryusuke Villemin, "Building an Orthonormal
//   Basis, Revisited", Journal of Computer Graphics Techniques 6(1), 2017;
//   the basis around a normal.

#ifndef UMBRA_DEVICE_DIRECT_LIGHT_H_
#define UMBRA_DEVICE_DIRECT_LIGHT_H_

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <numbers>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/render_data.h"
#include "umbra/device/sampler.h"
#include "umbra/device/single_source.h"
#include "umbra/device/transforms.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How a light emits, and so how it is sampled.
enum class EmissionKind : std::uint8_t {
  // No light holds the id, or it emits nothing (a portal).
  kNone,
  // From the surface of its shape: a sphere, a rect, a disk or a cylinder.
  kArea,
  // From infinitely far, within a cone around its +Z axis.
  kDistant,
  // From every direction, infinitely far.
  kDome,
};

// What a light emits, as the integrator reads it: plain data, which every
// device holds by light id in its own memory.
struct LightEmission {
  EmissionKind kind = EmissionKind::kNone;
  // The shape, of an area light.
  LightShape shape{};
  // L = intensity · 2ᴱ · color, linear RGB in ACEScg: the radiance of an
  // area light's surface before it is normalized, a dome's, or a distant
  // light's within its cone, normalized already; the illuminance of a
  // distant light whose cone is a single direction.
  Imath::V3f radiance{0.0F};
  // Whether an area light's radiance is divided by its world area.
  Normalization normalization = Normalization::kUnnormalized;
  // cos of the cone's half-angle around -Z, beyond which an area light
  // emits nothing; -1 for no cone.
  float cos_cone = -1.0F;
  // cos θ_max of a distant light's cone around +Z; 1 for a single
  // direction.
  float cos_max = 1.0F;
  // Its instances, a LightInstance each, from `first_instance` on.
  std::uint32_t first_instance = 0;
  std::uint32_t instance_count = 0;
};

// The motion samples of one instance of a light, light-to-world: `count`
// of them from `first` in the lights' keys.
struct LightInstance {
  std::uint32_t first = 0;
  std::uint32_t count = 0;
};

// Every light a device holds, as the integrator reads them: views of its
// tables, in its own memory.
struct SceneLights {
  // By light id.
  std::span<const LightEmission> lights;
  // The instances of every light, each light's together.
  std::span<const LightInstance> instances;
  // The motion samples of every instance, each instance's together.
  std::span<const Imath::M44f> keys;
};

// An affine light-to-world transform, as the integrator uses it: the
// images of the light's axes, its translation, and the cofactors of its
// linear part, which map normals and give the stretch of areas.
struct LightFrame {
  // a_x, a_y, a_z: where the transform takes the light's unit axes.
  Imath::V3f x_axis{0.0F};
  Imath::V3f y_axis{0.0F};
  Imath::V3f z_axis{0.0F};
  // Where it takes the light's origin, in meters.
  Imath::V3f translation{0.0F};
  // The rows of the cofactor matrix: a_y × a_z, a_z × a_x, a_x × a_y.
  Imath::V3f x_cofactor{0.0F};
  Imath::V3f y_cofactor{0.0F};
  Imath::V3f z_cofactor{0.0F};
  // det A = a_x · (a_y × a_z).
  float determinant = 0.0F;
};

// The frame of a light whose axes and origin go to `x_axis`, `y_axis`,
// `z_axis` and `translation`.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightFrame FrameOfAxes(
    const Imath::V3f& x_axis, const Imath::V3f& y_axis,
    const Imath::V3f& z_axis, const Imath::V3f& translation) UMBRA_NONBLOCKING {
  const Imath::V3f x_cofactor = y_axis.cross(z_axis);
  return {
      .x_axis = x_axis,
      .y_axis = y_axis,
      .z_axis = z_axis,
      .translation = translation,
      .x_cofactor = x_cofactor,
      .y_cofactor = z_axis.cross(x_axis),
      .z_cofactor = x_axis.cross(y_axis),
      .determinant = x_axis.dot(x_cofactor),
  };
}

// The frame of `transform`, for row vectors: its first three rows are the
// images of the axes, its last the translation.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightFrame FrameOf(
    const Imath::M44f& transform) UMBRA_NONBLOCKING {
  const auto& rows = transform.x;
  return FrameOfAxes({rows[0][0], rows[0][1], rows[0][2]},
                     {rows[1][0], rows[1][1], rows[1][2]},
                     {rows[2][0], rows[2][1], rows[2][2]},
                     {rows[3][0], rows[3][1], rows[3][2]});
}

namespace direct_light_internal {

// The image of the point `point` of the light's space.
UMBRA_HOST_DEVICE inline Imath::V3f ToWorld(
    const LightFrame& frame, const Imath::V3f& point) UMBRA_NONBLOCKING {
  return (point.x * frame.x_axis) + (point.y * frame.y_axis) +
         (point.z * frame.z_axis) + frame.translation;
}

// n · cof(A) for the normal `normal` of the light's space: the world normal
// times the stretch J of areas across it, and times the sign of det A.
UMBRA_HOST_DEVICE inline Imath::V3f StretchedNormal(
    const LightFrame& frame, const Imath::V3f& normal) UMBRA_NONBLOCKING {
  return (normal.x * frame.x_cofactor) + (normal.y * frame.y_cofactor) +
         (normal.z * frame.z_cofactor);
}

// v · A⁻¹ for the world vector `vector`: the vector of the light's space it
// is the image of; 0 when A has no inverse. A⁻¹ = cof(A)ᵀ / det A.
UMBRA_HOST_DEVICE inline Imath::V3f ToLight(
    const LightFrame& frame, const Imath::V3f& vector) UMBRA_NONBLOCKING {
  if (frame.determinant == 0.0F) {
    return Imath::V3f(0.0F);
  }
  return Imath::V3f(vector.dot(frame.x_cofactor), vector.dot(frame.y_cofactor),
                    vector.dot(frame.z_cofactor)) /
         frame.determinant;
}

// The area A_l of `shape` in the light's space, in m².
UMBRA_HOST_DEVICE inline float LocalArea(const LightShape& shape)
    UMBRA_NONBLOCKING {
  constexpr float kPi = std::numbers::pi_v<float>;
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return 4.0F * kPi * shape.radius * shape.radius;
    case LightShapeKind::kRect:
      return shape.width * shape.height;
    case LightShapeKind::kDisk:
      return kPi * shape.radius * shape.radius;
    case LightShapeKind::kCylinder:
      return 2.0F * kPi * shape.radius * shape.length;
  }
  return 0.0F;
}

// The world area A_w of `shape` placed by `frame`: exact for a rect and a
// disk, whose plane stretches by |a_x × a_y|; for a sphere and a cylinder,
// their area times the mean stretch of the planes they span, exact when
// the transform scales equally along every axis.
UMBRA_HOST_DEVICE inline float WorldArea(
    const LightShape& shape, const LightFrame& frame) UMBRA_NONBLOCKING {
  const float x_plane = frame.x_cofactor.length();
  const float y_plane = frame.y_cofactor.length();
  const float z_plane = frame.z_cofactor.length();
  float stretch = z_plane;
  if (shape.kind == LightShapeKind::kSphere) {
    stretch = (x_plane + y_plane + z_plane) / 3.0F;
  } else if (shape.kind == LightShapeKind::kCylinder) {
    // Its side's normals lie in YZ, across the planes of X with Y or Z.
    stretch = 0.5F * (y_plane + z_plane);
  }
  return LocalArea(shape) * stretch;
}

// The normal of `shape`, of unit length, that points the way it emits, at
// its point `point`, in the light's space: out of a sphere or a cylinder,
// towards -Z for a rect or a disk.
UMBRA_HOST_DEVICE inline Imath::V3f EmittingNormal(
    const LightShape& shape, const Imath::V3f& point) UMBRA_NONBLOCKING {
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return point.normalized();
    case LightShapeKind::kCylinder:
      return Imath::V3f(0.0F, point.y, point.z).normalized();
    case LightShapeKind::kRect:
    case LightShapeKind::kDisk:
      break;
  }
  return {0.0F, 0.0F, -1.0F};
}

// The point of the unit disk that the concentric map takes (u, v) of the
// unit square to: uniform by area, and keeping strata close.
UMBRA_HOST_DEVICE inline Imath::V2f ConcentricDisk(float u_value, float v_value)
    UMBRA_NONBLOCKING {
  // The point of the square [-1, 1]², whose concentric squares map onto
  // concentric circles.
  const float across = (2.0F * u_value) - 1.0F;
  const float along = (2.0F * v_value) - 1.0F;
  if (across == 0.0F && along == 0.0F) {
    return Imath::V2f(0.0F);
  }
  constexpr float kQuarterPi = std::numbers::pi_v<float> / 4.0F;
  const bool wide = std::fabs(across) > std::fabs(along);
  const float radius = wide ? across : along;
  const float angle =
      wide ? kQuarterPi * (along / across)
           : (2.0F * kQuarterPi) - (kQuarterPi * (across / along));
  return {radius * std::cos(angle), radius * std::sin(angle)};
}

// A point of `shape`, in the light's space, uniform by its area, from
// (u, v) uniform in the unit square.
UMBRA_HOST_DEVICE inline Imath::V3f PointOn(const LightShape& shape,
                                            float u_value,
                                            float v_value) UMBRA_NONBLOCKING {
  constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
  switch (shape.kind) {
    case LightShapeKind::kSphere: {
      // z uniform in [-1, 1] covers a sphere uniformly (Archimedes).
      const float height = 1.0F - (2.0F * u_value);
      const float ring = std::sqrt(std::fmax(0.0F, 1.0F - (height * height)));
      const float angle = kTwoPi * v_value;
      return shape.radius *
             Imath::V3f(ring * std::cos(angle), ring * std::sin(angle), height);
    }
    case LightShapeKind::kRect:
      return {(u_value - 0.5F) * shape.width, (v_value - 0.5F) * shape.height,
              0.0F};
    case LightShapeKind::kDisk: {
      const Imath::V2f disk = ConcentricDisk(u_value, v_value);
      return {shape.radius * disk.x, shape.radius * disk.y, 0.0F};
    }
    case LightShapeKind::kCylinder: {
      const float angle = kTwoPi * v_value;
      return {(u_value - 0.5F) * shape.length, shape.radius * std::cos(angle),
              shape.radius * std::sin(angle)};
    }
  }
  return Imath::V3f(0.0F);
}

// The radiance `emission`, an area light placed by `frame`, emits from its
// point `point` of its space towards the world direction `toward`, of unit
// length: 0 when it leaves from the side it does not emit from, or outside
// its cone.
UMBRA_HOST_DEVICE inline Imath::V3f EmittedFrom(
    const LightEmission& emission, const LightFrame& frame,
    const Imath::V3f& point, const Imath::V3f& toward) UMBRA_NONBLOCKING {
  const Imath::V3f local = ToLight(frame, toward);
  if (EmittingNormal(emission.shape, point).dot(local) <= 0.0F) {
    return Imath::V3f(0.0F);
  }
  // The angle with -Z, in the light's space: its cosine is −ẑ · ŵ.
  if (-local.normalized().z < emission.cos_cone) {
    return Imath::V3f(0.0F);
  }
  if (emission.normalization != Normalization::kNormalized) {
    return emission.radiance;
  }
  const float area = WorldArea(emission.shape, frame);
  return area > 0.0F ? emission.radiance / area : Imath::V3f(0.0F);
}

// Two unit vectors that make an orthonormal basis with the unit vector
// `normal`, with no branch but its sign.
struct Basis {
  Imath::V3f tangent{0.0F};
  Imath::V3f bitangent{0.0F};
};
UMBRA_HOST_DEVICE inline Basis BasisAround(const Imath::V3f& normal)
    UMBRA_NONBLOCKING {
  const float sign = std::copysign(1.0F, normal.z);
  const float scale = -1.0F / (sign + normal.z);
  const float shear = normal.x * normal.y * scale;
  return {
      .tangent =
          {
              1.0F + (sign * normal.x * normal.x * scale),
              sign * shear,
              -sign * normal.x,
          },
      .bitangent = {shear, sign + (normal.y * normal.y * scale), -normal.y},
  };
}

// The direction of the basis around `axis` at `cos_theta` from it and
// azimuth 2π `v_value`.
UMBRA_HOST_DEVICE inline Imath::V3f DirectionAround(
    const Imath::V3f& axis, float cos_theta, float v_value) UMBRA_NONBLOCKING {
  const float sin_theta =
      std::sqrt(std::fmax(0.0F, 1.0F - (cos_theta * cos_theta)));
  const float angle = 2.0F * std::numbers::pi_v<float> * v_value;
  const Basis basis = BasisAround(axis);
  return (sin_theta * std::cos(angle) * basis.tangent) +
         (sin_theta * std::sin(angle) * basis.bitangent) + (cos_theta * axis);
}

}  // namespace direct_light_internal

// The light-to-world transform of the instance `instance` of `lights` at
// `time`, from 0 when the shutter opens to 1 when it closes.
UMBRA_HOST_DEVICE [[nodiscard]] inline LightFrame InstanceFrame(
    const SceneLights& lights, std::uint32_t instance,
    float time) UMBRA_NONBLOCKING {
  const LightInstance& keys = *std::next(lights.instances.begin(), instance);
  return FrameOf(
      TransformAt(lights.keys.subspan(keys.first, keys.count), time));
}

// The radiance an area light `emission` placed by `frame` emits from its
// point `point`, in the world, towards the world direction `toward`, of
// unit length: what a camera ray that meets its shape there sees.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f EmittedRadiance(
    const LightEmission& emission, const LightFrame& frame,
    const Imath::V3f& point, const Imath::V3f& toward) UMBRA_NONBLOCKING {
  if (emission.kind != EmissionKind::kArea) {
    return Imath::V3f(0.0F);
  }
  return direct_light_internal::EmittedFrom(
      emission, frame,
      direct_light_internal::ToLight(frame, point - frame.translation), toward);
}

// The radiance the instance `instance` of `emission`, of `lights`, sends a
// ray of direction `direction`, of unit length, at `time`, that meets
// nothing: a dome's, or a distant light's when its cone holds the ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f InstanceBackground(
    const SceneLights& lights, const LightEmission& emission,
    std::uint32_t instance, const Imath::V3f& direction,
    float time) UMBRA_NONBLOCKING {
  if (emission.kind == EmissionKind::kDome) {
    return emission.radiance;
  }
  if (emission.kind != EmissionKind::kDistant || emission.cos_max >= 1.0F) {
    return Imath::V3f(0.0F);
  }
  const LightFrame frame = InstanceFrame(lights, instance, time);
  return direction.dot(frame.z_axis.normalized()) >= emission.cos_max
             ? emission.radiance
             : Imath::V3f(0.0F);
}

// The radiance a ray of direction `direction`, of unit length, at `time`,
// that meets nothing sees: every dome's, and each distant light's whose
// cone holds it.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f BackgroundRadiance(
    const SceneLights& lights, const Imath::V3f& direction,
    float time) UMBRA_NONBLOCKING {
  Imath::V3f radiance(0.0F);
  for (const LightEmission& emission : lights.lights) {
    const auto end = emission.first_instance + emission.instance_count;
    for (std::uint32_t instance = emission.first_instance; instance < end;
         ++instance) {
      radiance +=
          InstanceBackground(lights, emission, instance, direction, time);
    }
  }
  return radiance;
}

// A shadow ray: from `origin` along `direction`, of any length, it is
// blocked by anything it meets between 0 and `t_max`, in units of its
// direction, at `time`.
struct ShadowRay {
  Imath::V3f origin{0.0F};
  Imath::V3f direction{0.0F};
  float t_max = 0.0F;
  float time = 0.0F;
};

// The point of a surface the light is gathered at, as the camera ray met
// it.
struct ShadingPoint {
  // x, in meters in the world.
  Imath::V3f position{0.0F};
  // n_x: its geometric normal, of unit length, facing the camera ray.
  Imath::V3f normal{0.0F};
  // ρ, its base color: its albedo, from 0 to 1 per channel.
  Imath::V3f albedo{0.0F};
  // The camera ray's time.
  float time = 0.0F;
};

// How far a shadow ray leaves from the surface it starts on, relative to
// the size of the point's coordinates: float's spacing is 2⁻²³ of them, so
// this stays clear of rounding.
inline constexpr float kShadowOffset = 1e-4F;
// The fraction of the way to a point of a light at which a shadow ray
// towards it stops, short of the light itself.
inline constexpr float kShadowReach = 1.0F - 1e-4F;

// The origin of the shadow rays that leave `point`: x pushed off its
// surface along its normal.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f ShadowOrigin(
    const ShadingPoint& point) UMBRA_NONBLOCKING {
  const Imath::V3f& position = point.position;
  const float size = std::fmax(
      1.0F, std::fmax(std::fabs(position.x),
                      std::fmax(std::fabs(position.y), std::fabs(position.z))));
  return position + (kShadowOffset * size * point.normal);
}

namespace direct_light_internal {

// The estimate of the radiance `point` reflects from a dome `emission`,
// along a direction drawn with (u, v), cosine-weighted by Malley's method: a
// uniform point of the disk, lifted onto the hemisphere.
template <typename Occluded>
UMBRA_HOST_DEVICE inline Imath::V3f SampleDome(
    const LightEmission& emission, const ShadingPoint& point,
    const std::array<float, 2>& uniforms,
    const Occluded& occluded) UMBRA_NONBLOCKING {
  const Imath::V2f disk = ConcentricDisk(uniforms.front(), uniforms.back());
  const float lift = std::sqrt(std::fmax(0.0F, 1.0F - disk.dot(disk)));
  const Basis basis = BasisAround(point.normal);
  const ShadowRay ray{
      .origin = ShadowOrigin(point),
      .direction = (disk.x * basis.tangent) + (disk.y * basis.bitangent) +
                   (lift * point.normal),
      .t_max = kNoHit,
      .time = point.time,
  };
  return occluded(ray) ? Imath::V3f(0.0F) : point.albedo * emission.radiance;
}

// The estimate of the radiance `point` reflects from a distant light
// `emission` placed by `frame`, along a direction of its cone drawn with
// (u, v), uniform by solid angle, or along its one direction.
template <typename Occluded>
UMBRA_HOST_DEVICE inline Imath::V3f SampleDistant(
    const LightEmission& emission, const LightFrame& frame,
    const ShadingPoint& point, const std::array<float, 2>& uniforms,
    const Occluded& occluded) UMBRA_NONBLOCKING {
  const float u_value = uniforms.front();
  const float v_value = uniforms.back();
  constexpr float kPi = std::numbers::pi_v<float>;
  const Imath::V3f axis = frame.z_axis.normalized();
  const bool delta = emission.cos_max >= 1.0F;
  const ShadowRay ray{
      .origin = ShadowOrigin(point),
      .direction =
          delta ? axis
                : DirectionAround(axis,
                                  1.0F - (u_value * (1.0F - emission.cos_max)),
                                  v_value),
      .t_max = kNoHit,
      .time = point.time,
  };
  const float cos_x = point.normal.dot(ray.direction);
  if (cos_x <= 0.0F || occluded(ray)) {
    return Imath::V3f(0.0F);
  }
  // 1/pdf: the cone's solid angle, 1 for a delta.
  const float solid_angle =
      delta ? 1.0F : 2.0F * kPi * (1.0F - emission.cos_max);
  return (point.albedo / kPi) * emission.radiance * (cos_x * solid_angle);
}

// The estimate of the radiance `point` reflects from an area light
// `emission` placed by `frame`, from a point y of its shape drawn with
// (u, v), uniform by its area in its own space.
template <typename Occluded>
UMBRA_HOST_DEVICE inline Imath::V3f SampleArea(
    const LightEmission& emission, const LightFrame& frame,
    const ShadingPoint& point, const std::array<float, 2>& uniforms,
    const Occluded& occluded) UMBRA_NONBLOCKING {
  const float u_value = uniforms.front();
  const float v_value = uniforms.back();
  const Imath::V3f local = PointOn(emission.shape, u_value, v_value);
  const Imath::V3f target = ToWorld(frame, local);
  const Imath::V3f toward = point.position - target;
  const float distance_squared = toward.length2();
  if (distance_squared <= 0.0F) {
    return Imath::V3f(0.0F);
  }
  const Imath::V3f unit = toward / std::sqrt(distance_squared);
  const float cos_x = -point.normal.dot(unit);
  const Imath::V3f radiance = EmittedFrom(emission, frame, local, unit);
  if (cos_x <= 0.0F || radiance == Imath::V3f(0.0F)) {
    return Imath::V3f(0.0F);
  }
  const Imath::V3f origin = ShadowOrigin(point);
  if (occluded(ShadowRay{
          .origin = origin,
          .direction = target - origin,
          .t_max = kShadowReach,
          .time = point.time,
      })) {
    return Imath::V3f(0.0F);
  }
  // n_l · cof(A) is the world normal at y times the stretch J there, so
  // cos θ_y · J = |n_w · ŵ| · |n_l · cof(A)| = |(n_l · cof(A)) · ŵ|.
  const float cos_y_stretch = std::fabs(
      StretchedNormal(frame, EmittingNormal(emission.shape, local)).dot(unit));
  return (point.albedo / std::numbers::pi_v<float>)*radiance *
         (cos_x * cos_y_stretch * LocalArea(emission.shape) / distance_squared);
}

}  // namespace direct_light_internal

// One sample of one instance of a light: the instance's index among the
// instances of the lights, and the (u, v) it is drawn with, uniform in the
// unit square.
struct InstanceSample {
  std::uint32_t instance = 0;
  std::array<float, 2> uniforms{};
};

// The estimate of the radiance that `point` reflects from the instance of
// `emission` in `lights` that `sample` names, drawn with its uniforms,
// whose shadow rays `occluded`, callable as bool(const ShadowRay&), tests.
template <typename Occluded>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f SampleInstance(
    const SceneLights& lights, const LightEmission& emission,
    const InstanceSample& sample, const ShadingPoint& point,
    const Occluded& occluded) UMBRA_NONBLOCKING {
  namespace internal = direct_light_internal;
  switch (emission.kind) {
    case EmissionKind::kDome:
      return internal::SampleDome(emission, point, sample.uniforms, occluded);
    case EmissionKind::kDistant:
      return internal::SampleDistant(
          emission, InstanceFrame(lights, sample.instance, point.time), point,
          sample.uniforms, occluded);
    case EmissionKind::kArea:
      return internal::SampleArea(
          emission, InstanceFrame(lights, sample.instance, point.time), point,
          sample.uniforms, occluded);
    case EmissionKind::kNone:
      break;
  }
  return Imath::V3f(0.0F);
}

// The direct light `point` reflects towards the camera: the sum over every
// instance of every light of `lights` of one sample of it, each drawn from
// a domain of `sampler` of its own (SampleDomain::kLight, then the
// instance's index), whose shadow rays `occluded` tests.
template <typename Occluded>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::V3f DirectLight(
    const SceneLights& lights, const ShadingPoint& point,
    const Sampler& sampler, const Occluded& occluded) UMBRA_NONBLOCKING {
  const Sampler light_sampler =
      sampler.newDomain(static_cast<int>(SampleDomain::kLight));
  Imath::V3f radiance(0.0F);
  for (const LightEmission& emission : lights.lights) {
    if (emission.kind == EmissionKind::kNone) {
      continue;
    }
    const auto end = emission.first_instance + emission.instance_count;
    for (std::uint32_t instance = emission.first_instance; instance < end;
         ++instance) {
      InstanceSample sample{.instance = instance};
      light_sampler.newDomain(static_cast<int>(instance))
          .drawSample<2>(sample.uniforms.data());
      radiance += SampleInstance(lights, emission, sample, point, occluded);
    }
  }
  return radiance;
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DIRECT_LIGHT_H_
