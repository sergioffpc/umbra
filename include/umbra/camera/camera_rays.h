// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rays a camera casts through the pixels of a render product. The host
// makes a camera model once per product, from the camera and the frame
// parameters (include/umbra/camera/frame_camera.h); GenerateRay, single-source,
// turns a pixel and its samples into a ray in world space, on the hot path,
// without allocating (docs/adr/0003-no-allocations-on-the-hot-path.md). Every
// path a render traces starts with one of these rays.
//
// Camera space. A camera has its own right-handed frame, in meters: its
// origin is the center of its lens, it looks down its -Z axis, +X is to
// the right of the image and +Y up. Its camera-to-world transform, affine
// and for row vectors (see include/umbra/math/transform.h), places that
// frame in the world, one transform per motion sample.
//
// The pinhole camera. Every ray passes through one point, the center of
// projection at the origin. The film, the camera's aperture of a_w × a_h
// meters, lies at the focal length F behind it; by similar triangles, the
// film is equivalent to a window in front of the camera, upright, on the
// plane z = −1, of size a_w / F × a_h / F: the screen window. A point
// (s_x, s_y) of that window is seen along the direction (s_x, s_y, −1),
// and the horizontal field of view is θ = 2 atan(a_w / (2F)). Before that,
// the aperture is conformed to the image's aspect ratio (see
// include/umbra/device/image.h), and its offset (o_x, o_y), in meters,
// shifts the window: it spans s_x from (o_x − a_w/2) / F to
// (o_x + a_w/2) / F, and s_y alike.
//
// From pixel to screen. A sample of the pixel at column i and row j, its
// offset (δ_x, δ_y) from the pixel's center drawn from the pixel filter
// (see include/umbra/film/pixel_filter.h), lies at the continuous pixel
// coordinates (i + 1/2 + δ_x, j + 1/2 + δ_y), whose fractions of the
// image, y up (unlike the Ndc of include/umbra/math/spaces.h), are
//
//   u = (i + 1/2 + δ_x) / R_w,   v = 1 − (j + 1/2 + δ_y) / R_h
//
// with R_w × R_h the resolution. The screen point is s = s_min + (u·S_w,
// v·S_h), with s_min the window's bottom left and S_w × S_h its size.
//
// The orthographic camera. Rays are parallel to the axis: the screen window
// is the conformed aperture itself, in meters, on the plane z = 0, and the
// ray through s leaves from (s_x, s_y, 0) along (0, 0, −1). The focal
// length plays no part, nor does the lens.
//
// The thin lens. A real lens gathers light over an opening of diameter
// D = F / N, with N the f-number (f_stop), so of radius r = F / (2N); a
// thin lens of that radius in the plane z = 0 focuses every ray from one
// point of the plane in focus, z = −d with d the focus distance in meters,
// onto one point of the film. So the rays of a film point are those from
// every point of the lens toward the point where its pinhole ray meets
// the plane in focus, P = d·(s_x, s_y, −1). GenerateRay picks a point of
// the lens, (r ξ_x, r ξ_y, 0) with ξ a uniform point of the unit disk, and
// casts the ray from it toward P. A point at distance z from the lens,
// off that plane, spreads over a circle of confusion of diameter
// D·|z − d| / z on the plane in focus: what lies near d is sharp, what lies
// far from it blurs, and the blur grows with the opening, as N falls.
// That is depth of field. The lens is sampled uniformly over its area,
// with a density of 1 / (π r²) per m², so every lens sample weighs alike.
// The window, and so the field of view, is the pinhole's at every focus
// distance: a real thin lens focused at d sits at F·d / (d − F) from the
// film, which narrows its field slightly as it focuses closer; this model
// leaves that out. With an f-number or a focus distance of 0, an
// orthographic camera, or depth of field disabled, the lens is a pinhole.
//
// The concentric mapping of Shirley and Chiu turns the two lens uniforms
// into the point of the disk. It maps concentric squares of [−1, 1]² to
// concentric circles, so it preserves area, and so the uniform density,
// and distorts the strata of a stratified sample little; the polar mapping
// r = √u, φ = 2πv would stretch them into long slivers.
//
// The clipping range. The camera sees only what lies between the planes
// z = −n and z = −f across its axis, n and f its near and far distances.
// Every ray leaves from the plane z = 0, so a ray of unit direction ω in
// camera space reaches them at t = n / (−ω_z) and t = f / (−ω_z): an
// oblique ray reaches them farther along it than the axial one. The
// camera-to-world transform may scale lengths; distances along the ray in
// the world are those in camera space times the length the transform gives
// ω.
//
// Time. Each ray is cast at a time τ from 0, when the shutter opens, to 1, when
// it closes (see src/delegate/motion.h for the shutter and motion samples).
// With motion blur, τ is the ray's time sample, uniform over the shutter, so
// that a pixel averages what it sees over the whole shutter. The camera's
// transform at τ interpolates its K motion samples, equally spaced over the
// shutter: between samples k and k + 1, with k = ⌊τ (K − 1)⌋ kept below K − 1,
// it is the linear interpolation of their 16 numbers, M = (1 − λ) Mₖ + λ Mₖ₊₁,
// λ = τ (K − 1) − k. That is exact for a camera that translates; for one that
// turns, the interpolated matrix is not a rotation and the ray's origin follows
// the chord rather than the arc, an error that falls as the motion samples grow
// closer. The ray's direction is normalized again in the world (see
// include/umbra/math/direction.h). Without motion blur, every ray is cast at
// the frame's own time within the shutter.
//
// The camera's exposure (Camera::exposure_scale) scales the radiance
// (the flux a ray carries per unit projected area and solid angle, in
// W/(m²·sr); see src/delegate/light.h) a pixel receives, not its rays: the
// camera model does not hold it.
//
// Sources:
// - Peter Shirley and Kenneth Chiu, "A Low Distortion Map Between Disk and
//   Square", Journal of Graphics Tools 2(3), 1997,
//   doi:10.1080/10867651.1997.10487479; the concentric map, here in its
//   compact form with a signed radius, one branch for the wedges where
//   |x| > |y| and one for the others, rather than four.
// - Robert L. Cook, Thomas Porter and Loren Carpenter, "Distributed Ray
//   Tracing", Computer Graphics 18(3) (Proceedings of SIGGRAPH 84), 1984,
//   doi:10.1145/964965.808590; the depth-of-field and motion-blur
//   sections: sampling the lens and the shutter with each ray.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/projection.h"
#include "umbra/math/ray.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::camera {

// The most motion samples of a camera's transform a camera model holds: it
// is plain data of a fixed size, which a GPU reads as the host writes it.
inline constexpr std::size_t kMaxCameraSamples = 16;

// A camera as GenerateRay reads it, for one render product: plain data in
// float, everything derived from the camera and the frame once, on the
// host, so that each ray costs only its own arithmetic.
struct CameraModel {
  // Whether rays fan out from the lens or run parallel to the axis.
  device::Projection projection = device::Projection::kPerspective;
  // The camera-to-world transform, for row vectors, one per motion sample,
  // equally spaced over the shutter: `samples` of them.
  std::array<math::Transformf<math::Camera, math::World>, kMaxCameraSamples>
      camera_to_world{};
  // How many of camera_to_world are the camera's, from 1 to
  // kMaxCameraSamples.
  std::uint32_t samples = 1;
  // The resolution of the image, R_w and R_h: its width and height in
  // pixels, as floats.
  math::Vector2f<math::Raster> resolution;
  // The bottom left of the screen window, in camera space: on the plane at
  // a distance of 1 for a perspective camera, unitless, in meters for an
  // orthographic one. The aperture is conformed to the image and its offset
  // applied.
  math::Point2f<math::Screen> screen_min;
  // The screen window's width and height, in the units of screen_min.
  math::Vector2f<math::Screen> screen_size;
  // The lens's radius r = F / (2N): 0 for a pinhole.
  core::Meters<float> lens_radius{0.0F};
  // The distance d from the lens to the plane in focus, along the camera's
  // -Z axis; read only when lens_radius is positive.
  core::Meters<float> focus_distance{0.0F};
  // The near clipping distance n, along the camera's -Z axis.
  core::Meters<float> near{0.0F};
  // The far clipping distance f, along the camera's -Z axis.
  core::Meters<float> far{0.0F};
  // Whether rays take their time from their samples or the frame's.
  device::MotionBlur motion_blur = device::MotionBlur::kEnabled;
  // When the frame is, from 0 when the shutter opens to 1 when it closes:
  // the time of every ray without motion blur.
  float frame_time = 0.0F;
};
// A program reads it as the host writes it.
static_assert(sizeof(CameraModel) == 1080);

// The projection of `camera`, its aperture conformed to `image`, from its
// own space to the NDC of OpenEXR's worldToNDC: the screen window from
// (0, 0) at its top left to (1, 1) at its bottom right, once divided by w,
// and the clipping range from 0 to 1 in z. For row vectors, as every
// transform is. A render product's file carries world-to-camera times it,
// so that a compositor can find where a world point lands in the image.
// For a perspective camera, w = −z, the point's distance along the axis,
// and z / w rises from 0 at the near plane to 1 at the far one, not
// linearly in distance; for an orthographic one, w = 1 and z rises
// linearly. The lens plays no part: NDC is the pinhole's.
[[nodiscard]] math::Projectiond<math::Camera> CameraToNdc(
    const device::Camera& camera, const device::Image& image);

// The samples a camera ray takes (see include/umbra/sampling/sampler.h).
struct CameraSamples {
  // Its offset (δ_x, δ_y) from its pixel's center, in pixels, x to the
  // right and y down, already drawn from the pixel filter: within ±0.75.
  math::Vector2f<math::Raster> filter;
  // Where it leaves the lens: two uniforms in [0, 1)², which the concentric
  // mapping turns into a point of the lens.
  math::Point2f<math::UnitSquare> lens;
  // When it is cast: a uniform in [0, 1), the fraction of the shutter.
  float time = 0.0F;
};

// A ray in world space, in meters.
struct CameraRay {
  // Where it leaves the camera: the lens point, the lens's center for a
  // pinhole, or the screen point for an orthographic camera.
  math::Pointf<math::World> origin;
  // Its direction, of unit length, which makes its t a distance in meters
  // (math::DistanceAlong in include/umbra/math/ray.h).
  math::Directionf<math::World> direction;
  // The t at which it crosses the near and the far clipping planes: it sees
  // only what lies from t_min to t_max.
  math::RayParameter<float> t_min{0.0F};
  // See t_min.
  math::RayParameter<float> t_max{0.0F};
  // When it is cast, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
};

namespace camera_rays_internal {

// The point of the unit disk at `uniform`, in [0, 1)², by Shirley and
// Chiu's concentric mapping: uniform in area when `uniform` is uniform.
UMBRA_HOST_DEVICE inline math::Point2f<math::Lens> ConcentricDisk(
    const math::Point2f<math::UnitSquare>& uniform) UMBRA_NONBLOCKING {
  constexpr float kQuarterPi = 0.25F * std::numbers::pi_v<float>;
  // The square [−1, 1]², centered on the disk's center.
  const float across = (2.0F * uniform.x()) - 1.0F;
  const float down = (2.0F * uniform.y()) - 1.0F;
  // The center maps to itself; it would divide by 0 below.
  if (across == 0.0F && down == 0.0F) {
    return {};
  }
  // A point on the square of half-side a = max(|x|, |y|) maps to the circle
  // of radius a, the angle growing linearly along each side: in the wedges
  // where |x| > |y|, r = x and φ = (π/4)(y/x); in the others, r = y and
  // φ = π/2 − (π/4)(x/y). A negative r reflects the point through the
  // center, which covers the opposite wedge with the same formula.
  const bool wide = std::fabs(across) > std::fabs(down);
  const float radius = wide ? across : down;
  const core::Radians<float> angle(wide ? kQuarterPi * (down / across)
                                        : (2.0F * kQuarterPi) -
                                              (kQuarterPi * (across / down)));
  return {radius * math::Cos(angle), radius * math::Sin(angle)};
}

// The camera-to-world transform of `model` at `time`, from 0 when the
// shutter opens to 1 when it closes: its motion samples interpolated
// linearly, entry by entry, between the two that bracket it.
UMBRA_HOST_DEVICE inline math::Transformf<math::Camera, math::World>
CameraToWorld(const CameraModel& model, float time) UMBRA_NONBLOCKING {
  if (model.samples <= 1) {
    return model.camera_to_world.front();
  }
  // τ (K − 1): where the time falls among the samples, which are 1 apart.
  const float position = time * static_cast<float>(model.samples - 1);
  // The first sample of the last pair: at τ = 1 the interpolation runs
  // from it with λ = 1, rather than past the end.
  const std::uint32_t last = model.samples - 2;
  const auto floor = static_cast<std::uint32_t>(std::fmax(position, 0.0F));
  const std::uint32_t index = floor < last ? floor : last;
  // Device code has no at(); the index stays below `samples`.
  const auto* const before = std::next(model.camera_to_world.begin(), index);
  return math::Lerp(*before, *std::next(before),
                    position - static_cast<float>(index));
}

// The point of the screen window, in camera space, that the sample of
// `filter` at the pixel at `column` and `row` sees: s = s_min + (u S_w,
// v S_h), with (u, v) the sample's fractions of the image.
UMBRA_HOST_DEVICE inline math::Point2f<math::Screen> ScreenPoint(
    const CameraModel& model, std::int32_t column, std::int32_t row,
    const math::Vector2f<math::Raster>& filter) UMBRA_NONBLOCKING {
  // The sample's fractions of the image: y up from the bottom.
  const float fraction_x =
      (static_cast<float>(column) + 0.5F + filter.x()) / model.resolution.x();
  const float fraction_y =
      1.0F -
      ((static_cast<float>(row) + 0.5F + filter.y()) / model.resolution.y());
  return {
      model.screen_min.x() + (fraction_x * model.screen_size.x()),
      model.screen_min.y() + (fraction_y * model.screen_size.y()),
  };
}

// A ray in camera space, its direction of any length.
struct LocalRay {
  // On the plane z = 0, in meters.
  math::Pointf<math::Camera> origin;
  // Toward -Z, not normalized: WorldRay normalizes it once.
  math::Vectorf<math::Camera> direction;
};

// The ray in camera space through `screen`, from the point of the lens at
// `lens`, two uniforms: orthographic, pinhole or thin lens, as the model
// says.
UMBRA_HOST_DEVICE inline LocalRay CameraSpaceRay(
    const CameraModel& model, const math::Point2f<math::Screen>& screen,
    const math::Point2f<math::UnitSquare>& lens) UMBRA_NONBLOCKING {
  if (model.projection == device::Projection::kOrthographic) {
    return {
        .origin = {screen.x(), screen.y(), 0.0F},
        .direction = {0.0F, 0.0F, -1.0F},
    };
  }
  // The pinhole ray's direction, to the screen point on the plane z = −1.
  const math::Vectorf<math::Camera> pinhole(screen.x(), screen.y(), -1.0F);
  if (model.lens_radius <= core::Meters<float>()) {
    return {.origin = {}, .direction = pinhole};
  }
  const math::Point2f<math::Lens> disk = ConcentricDisk(lens);
  // Coordinates are numbers, in meters.
  const float lens_radius = model.lens_radius.Value();
  const math::Pointf<math::Camera> origin(lens_radius * disk.x(),
                                          lens_radius * disk.y(), 0.0F);
  // Toward where the pinhole ray meets the plane in focus, P = d·pinhole,
  // on the plane z = −d: `pinhole` is 1 long along the axis, not along
  // itself, so d is a multiple of it here, not a distance along it.
  const math::Pointf<math::Camera> in_focus =
      math::Pointf<math::Camera>() + (model.focus_distance.Value() * pinhole);
  return {
      .origin = origin,
      .direction = in_focus - origin,
  };
}

// `local`, cast at `time`, in world space, by the transform the camera of
// `model` has then.
UMBRA_HOST_DEVICE inline CameraRay WorldRay(const CameraModel& model,
                                            const LocalRay& local,
                                            float time) UMBRA_NONBLOCKING {
  // Normalized in camera space, so that its z gives the clipping distances.
  const math::Directionf<math::Camera> direction =
      math::Normalized(local.direction).direction;
  const math::Transformf<math::Camera, math::World> camera_to_world =
      CameraToWorld(model, time);
  // Normalized again in the world, its length there is how much the
  // transform lengthens a unit vector along the ray: distances along it
  // grow by as much in the world.
  const math::Normalization<math::World, float> in_world =
      math::Normalized(camera_to_world(direction));
  // The clipping planes are across the camera's axis, from its origin.
  const float axial = -direction.z();
  return {
      .origin = camera_to_world(local.origin),
      .direction = in_world.direction,
      .t_min = math::ParameterAt(in_world.direction,
                                 in_world.length * model.near / axial),
      .t_max = math::ParameterAt(in_world.direction,
                                 in_world.length * model.far / axial),
      .time = time,
  };
}

}  // namespace camera_rays_internal

// The ray `model` casts through the pixel at `column` and `row` of its image,
// with `samples`: through the point the filter offsets from the pixel's
// center, from the point of the lens the lens samples give toward the plane
// in focus, at the time within the shutter the time sample gives, or at the
// frame's without motion blur. Any column and row, overscan included. The
// transforms of `model` have an inverse: one that flattens the ray gives it
// no direction.
UMBRA_HOST_DEVICE [[nodiscard]] inline CameraRay GenerateRay(
    const CameraModel& model, std::int32_t column, std::int32_t row,
    const CameraSamples& samples) UMBRA_NONBLOCKING {
  using camera_rays_internal::CameraSpaceRay;
  using camera_rays_internal::LocalRay;
  using camera_rays_internal::ScreenPoint;
  using camera_rays_internal::WorldRay;
  UMBRA_EXPECTS(model.samples >= 1 && model.samples <= kMaxCameraSamples,
                "a camera model holds the motion samples it counts");
  UMBRA_EXPECTS(model.resolution.x() > 0.0F && model.resolution.y() > 0.0F,
                "a pixel belongs to an image that has some");
  UMBRA_EXPECTS(math::IsWithinUnit(samples.lens),
                "a point of the lens is mapped from one of the unit square");
  const LocalRay local = CameraSpaceRay(
      model, ScreenPoint(model, column, row, samples.filter), samples.lens);
  const float time = model.motion_blur == device::MotionBlur::kEnabled
                         ? samples.time
                         : model.frame_time;
  UMBRA_EXPECTS(math::IsWithinUnit(time),
                "a ray is cast while the shutter is open");
  const CameraRay ray = WorldRay(model, local, time);
  UMBRA_ENSURES(math::IsFinite(ray.origin) && math::IsUnitLength(ray.direction),
                "a camera whose transform has an inverse flattens no ray");
  return ray;
}

}  // namespace umbra::camera

UMBRA_ASSUME_NONNULL_END
