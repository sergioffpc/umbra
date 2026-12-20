// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rays a camera casts through the pixels of a render product. Every
// path of a render starts with one of these rays. The host makes a camera
// model once per product, from the camera and the frame parameters
// (include/umbra/render/backend/camera/camera_model.h). GenerateRay turns a
// pixel and its samples into a ray in world space. GenerateRay is
// single-source, runs on the hot path, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Camera space. Camera space is the camera's own right-handed frame, in
// meters. Its origin is the center of the lens. The camera looks down its
// −Z axis. +X points to the right of the image, and +Y points up. The
// camera-to-world transform places camera space in the world, one
// transform per motion sample. The transform is affine and for row vectors
// (include/umbra/base/math/transform.h).
//
// The pinhole camera. Every ray of a pinhole camera passes through one
// point, the center of projection, at the origin. The film is the camera's
// aperture, a_w × a_h meters. The film lies at the focal length F behind
// the center. By similar triangles, the film equals an upright window in
// front of the camera. That window is the screen window. It lies on the
// plane z = −1, and measures a_w / F × a_h / F. The camera sees a point
// (s_x, s_y) of the window along the direction (s_x, s_y, −1). The
// horizontal field of view is
//
//   θ = 2 atan(a_w / (2F))
//
// For example, a_w = 36 mm and F = 50 mm give θ ≈ 39.6°.
//
// Two steps come first. The aperture is conformed to the image's aspect
// ratio (include/umbra/contract/product/image.h). Then the aperture offset
// (o_x, o_y), in meters, shifts the window. So the window spans s_x from (o_x −
// a_w/2) / F to (o_x + a_w/2) / F, and s_y alike.
//
// From pixel to screen. Each sample of a pixel lands at an offset from the
// pixel's center. The pixel filter draws that offset (δ_x, δ_y)
// (include/umbra/render/backend/pixel/pixel_filter.h). The sample of the pixel
// at column i and row j lies at the continuous pixel coordinates (i + ½ + δ_x,
// j + ½ + δ_y). Its fractions of the image, with y up, are
//
//   u = (i + ½ + δ_x) / R_w,   v = 1 − (j + ½ + δ_y) / R_h
//
// with R_w × R_h the resolution. Here v points up, unlike the y of NDC
// (include/umbra/base/math/spaces.h). The screen point is
//
//   s = s_min + (u·S_w, v·S_h)
//
// with s_min the window's bottom left and S_w × S_h its size. For example,
// the center of pixel (0, 0) of a 4 × 4 image has u = 1/8 and v = 7/8.
//
// The orthographic camera. Every ray of an orthographic camera runs
// parallel to the axis. The screen window is the conformed aperture
// itself, in meters, on the plane z = 0. The ray through s leaves from
// (s_x, s_y, 0) along (0, 0, −1). The focal length plays no part, and
// neither does the lens.
//
// The thin lens. A real lens gathers light over an opening, not through a
// point. The opening's diameter is D = F / N, with N the f-number
// (f_stop). So the lens's radius is r = F / (2N). A thin lens of that
// radius lies in the plane z = 0. The plane in focus lies at z = −d, with d
// the focus distance in meters. The lens focuses every ray from one point
// of the plane in focus onto one point of the film.
//
// So the rays of a film point leave every point of the lens. They all aim
// at the point where the film point's pinhole ray meets the plane in focus:
//
//   P = d·(s_x, s_y, −1)
//
// GenerateRay picks a point of the lens, (r ξ_x, r ξ_y, 0), with ξ a
// uniform point of the unit disk. GenerateRay casts the ray from that point
// toward P.
//
// Depth of field follows. A point at distance z from the lens, off the
// plane in focus, spreads over a circle of confusion on that plane. The
// circle's diameter is
//
//   D·|z − d| / z
//
// What lies near d is sharp, and what lies far from d blurs. The blur
// grows with the opening, as N falls. For example, D = 25 mm, d = 2 m and
// z = 4 m give a circle 12.5 mm across.
//
// The lens is sampled uniformly over its area, with a density of
// 1 / (π r²) per m². So every lens sample weighs alike. The window, and so
// the field of view, stays the pinhole's at every focus distance. A real
// thin lens focused at d sits at F·d / (d − F) from the film, which
// narrows its field slightly as it focuses closer. This model leaves that
// out. The lens is a pinhole in four cases: an f-number of 0, a focus
// distance of 0, an orthographic camera, or depth of field disabled.
//
// The concentric mapping. The concentric mapping of Shirley and Chiu turns
// the two lens uniforms into a point of the disk. It maps concentric
// squares of [−1, 1]² to concentric circles. So it preserves area, and with
// it the uniform density. It also distorts the strata of a stratified
// sample little. The polar mapping r = √u, φ = 2πv would stretch the strata
// into long slivers.
//
// The clipping range. The camera sees only what lies between two planes
// across its axis: z = −n and z = −f. Here n is the near distance and f the
// far distance. Every ray leaves from the plane z = 0. So a ray of unit
// direction ω in camera space reaches the planes at
//
//   t = n / (−ω_z)   and   t = f / (−ω_z)
//
// An oblique ray reaches the planes farther along than the axial one. For
// example, ω_z = −0.5 and n = 1 m give t = 2 m. The camera-to-world
// transform may scale lengths. A distance along the ray in the world is
// the distance in camera space times the length the transform gives ω.
//
// Time. Each ray is cast at a time τ within the shutter. The time runs from
// 0, when the shutter opens, to 1, when it closes.
// include/umbra/render/frontend/delegate/motion.h explains the shutter and
// motion samples. With motion blur, τ is the ray's time sample, uniform over
// the shutter. So a pixel averages what it sees over the whole shutter. Without
// motion blur, every ray is cast at the frame's own time within the shutter.
//
// The camera's transform at τ interpolates its K motion samples, which are
// equally spaced over the shutter. Between samples k and k + 1, the
// transform is the linear interpolation of their 16 numbers:
//
//   M = (1 − λ) Mₖ + λ Mₖ₊₁,   k = ⌊τ (K − 1)⌋,   λ = τ (K − 1) − k
//
// with k kept below K − 1. For example, K = 3 and τ = 0.75 give k = 1 and
// λ = 0.5. The interpolation is exact for a camera that translates. For a
// camera that turns, the interpolated transform is not a rotation. The
// ray's origin then follows the chord rather than the arc. That error falls
// as the motion samples grow closer. The ray's direction is normalized
// again in the world (include/umbra/base/math/direction.h).
//
// Exposure. The camera's exposure (Camera::exposure_scale) scales the
// radiance a pixel receives, not the pixel's rays. Radiance is the flux a
// ray carries per unit projected area and solid angle, in W/(m²·sr)
// (include/umbra/render/frontend/delegate/light.h). The camera model holds the
// scale for the film, which applies it
// (include/umbra/render/backend/pixel/accumulation.h).
//
// Sources:
// - Peter Shirley and Kenneth Chiu, "A Low Distortion Map Between Disk and
//   Square", Journal of Graphics Tools 2(3), 1997,
//   doi:10.1080/10867651.1997.10487479. The concentric map. umbra uses its
//   compact form with a signed radius. That form has one branch for the
//   wedges where |x| > |y| and one for the others, rather than four.
// - Robert L. Cook, Thomas Porter and Loren Carpenter, "Distributed Ray
//   Tracing", Computer Graphics 18(3) (Proceedings of SIGGRAPH 84), 1984,
//   doi:10.1145/964965.808590. The sections on depth of field and motion
//   blur: each ray samples the lens and the shutter.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::camera {

// The most motion samples of a camera's transform that a camera model
// holds. The model is plain data of a fixed size, so a GPU reads the model
// as the host writes it.
inline constexpr std::size_t kMaxCameraSamples = 16;

// A camera as GenerateRay reads it, for one render product. The model is
// plain data in float. The host derives everything in it once, from the
// camera and the frame. So each ray costs only its own arithmetic.
struct CameraModel {
  // Whether the rays fan out from the lens or run parallel to the axis.
  contract::prim::Projection projection =
      contract::prim::Projection::kPerspective;
  // The camera-to-world transforms, for row vectors, one per motion sample.
  // The first `samples` of them are the camera's, equally spaced over the
  // shutter.
  std::array<base::math::Transformf<base::math::Camera, base::math::World>,
             kMaxCameraSamples>
      camera_to_world{};
  // How many of camera_to_world are the camera's, from 1 to
  // kMaxCameraSamples.
  base::quantity::MotionSampleCount samples{1};
  // The resolution of the image, R_w × R_h, in pixels, as floats.
  base::math::Vector2f<base::math::Raster> resolution;
  // The bottom left of the screen window, in camera space. For a
  // perspective camera, the window lies on the plane at a distance of 1,
  // and is unitless. For an orthographic camera, the window is in meters.
  // The window holds the aperture conformed to the image and shifted by its
  // offset.
  base::math::Point2f<base::math::Screen> screen_min;
  // The screen window's width and height, in the units of screen_min.
  base::math::Vector2f<base::math::Screen> screen_size;
  // The lens's radius r = F / (2N), or 0 for a pinhole.
  base::quantity::Meters<float> lens_radius{0.0F};
  // The distance d from the lens to the plane in focus, along the camera's
  // −Z axis. GenerateRay reads it only when lens_radius is positive.
  base::quantity::Meters<float> focus_distance{0.0F};
  // The near clipping distance n, along the camera's −Z axis.
  base::quantity::Meters<float> near{0.0F};
  // The far clipping distance f, along the camera's −Z axis.
  base::quantity::Meters<float> far{0.0F};
  // Whether each ray takes its time from its time sample or from the
  // frame.
  contract::product::MotionBlur motion_blur =
      contract::product::MotionBlur::kEnabled;
  // When the frame is within the shutter. Every ray is cast at this time
  // without motion blur.
  base::quantity::ShutterFraction frame_time{0.0F};
  // The linear scale of the camera's physical exposure, finite and positive.
  // The film scales the light of every sample by it. The rays ignore it.
  // NOLINTNEXTLINE(umbra-unit-field): a linear scale has no unit.
  float exposure_scale = 1.0F;
};
// A GPU program reads the model's bytes as the host writes them, so the
// size is fixed.
static_assert(sizeof(CameraModel) == 1084);

// The projection of `camera` from camera space to NDC, with the aperture
// conformed to `image`. NDC follows OpenEXR's worldToNDC. Once divided by
// w, the screen window runs from (0, 0) at its top left to (1, 1) at its
// bottom right. The clipping range runs from 0 to 1 in z. The projection is
// for row vectors, as every transform is.
//
// A render product's file carries world-to-camera times this projection.
// With it, a compositor finds where a world point lands in the image.
//
// - Perspective camera: w = −z, the point's distance along the axis. z / w
//   rises from 0 at the near plane to 1 at the far one, not linearly in
//   distance.
// - Orthographic camera: w = 1, and z rises linearly.
//
// The lens plays no part: NDC is the pinhole's.
[[nodiscard]] base::math::Projectiond<base::math::Camera> CameraToNdc(
    const contract::prim::Camera& camera,
    const contract::product::Image& image);

// The samples a camera ray takes
// (include/umbra/render/backend/sampler/sampler.h).
struct CameraSamples {
  // The ray's offset (δ_x, δ_y) from its pixel's center, in pixels, x to
  // the right and y down. The pixel filter has already drawn it, within
  // ±0.75.
  base::math::Vector2f<base::math::Raster> filter;
  // Where the ray leaves the lens: two uniforms in [0, 1)². The concentric
  // mapping turns them into a point of the lens.
  base::math::Point2f<base::math::UnitSquare> lens;
  // When the ray is cast: a uniform in [0, 1), taken as the fraction of
  // the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

// A ray in world space, in meters.
struct CameraRay {
  // Where the ray leaves the camera: the lens point for a thin lens, the
  // lens's center for a pinhole, or the screen point for an orthographic
  // camera.
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of unit length. So the ray parameter t is a
  // distance in meters (base::math::DistanceAlong in
  // include/umbra/base/math/ray.h).
  base::math::Directionf<base::math::World> direction;
  // The t at which the ray crosses the near clipping plane. The ray sees
  // only what lies from t_min to t_max.
  base::math::RayParameter<float> t_min{0.0F};
  // The t at which the ray crosses the far clipping plane. See t_min.
  base::math::RayParameter<float> t_max{0.0F};
  // When the ray is cast, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

namespace camera_rays_internal {

// The point of the unit disk at `uniform`, in [0, 1)², by Shirley and
// Chiu's concentric mapping. The point is uniform in area when `uniform` is
// uniform.
UMBRA_HOST_DEVICE inline base::math::Point2f<base::math::Lens> ConcentricDisk(
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  constexpr float kQuarterPi = 0.25F * std::numbers::pi_v<float>;
  // The square [−1, 1]², centered on the disk's center.
  const float across = (2.0F * uniform.x()) - 1.0F;
  const float down = (2.0F * uniform.y()) - 1.0F;
  // The center maps to itself. The formula below would divide by 0 there.
  if (across == 0.0F && down == 0.0F) {
    return {};
  }
  // A point on the square of half-side a = max(|x|, |y|) maps to the circle
  // of radius a. The angle grows linearly along each side:
  //
  //   |x| > |y|:   r = x,   φ = (π/4)(y/x)
  //   otherwise:   r = y,   φ = π/2 − (π/4)(x/y)
  //
  // A negative r reflects the point through the center. So the same formula
  // covers the opposite wedge.
  const bool wide = std::fabs(across) > std::fabs(down);
  const float radius = wide ? across : down;
  const base::quantity::Radians<float> angle(
      wide ? kQuarterPi * (down / across)
           : (2.0F * kQuarterPi) - (kQuarterPi * (across / down)));
  return {radius * base::math::Cos(angle), radius * base::math::Sin(angle)};
}

// The camera-to-world transform of `model` at `time`, a fraction τ of the
// shutter. The function interpolates linearly, entry by entry, between the
// two motion samples that bracket `time`.
UMBRA_HOST_DEVICE inline base::math::Transformf<base::math::Camera,
                                                base::math::World>
CameraToWorld(const CameraModel& model,
              base::quantity::ShutterFraction time) UMBRA_NONBLOCKING {
  const std::uint32_t samples = model.samples.Value();
  if (samples <= 1) {
    return model.camera_to_world.front();
  }
  // τ (K − 1): where the time falls among the samples, which lie 1 apart.
  const float position = time.Value() * static_cast<float>(samples - 1);
  // The first sample of the last pair. At τ = 1, the interpolation runs
  // from this sample with λ = 1, rather than past the end.
  const std::uint32_t last = samples - 2;
  const auto floor = static_cast<std::uint32_t>(std::fmax(position, 0.0F));
  const std::uint32_t index = floor < last ? floor : last;
  // Device code has no at(). The index stays below `samples`.
  const auto* const before = std::next(model.camera_to_world.begin(), index);
  return base::math::Lerp(*before, *std::next(before),
                          position - static_cast<float>(index));
}

// The point of the screen window, in camera space, that a sample sees. The
// sample lies at the offset `filter` within `pixel`. The point is
// s = s_min + (u·S_w, v·S_h), with (u, v) the sample's fractions of the
// image.
UMBRA_HOST_DEVICE inline base::math::Point2f<base::math::Screen> ScreenPoint(
    const CameraModel& model,
    const base::math::Point2i<base::math::Raster>& pixel,
    const base::math::Vector2f<base::math::Raster>& filter) UMBRA_NONBLOCKING {
  // The sample's fractions of the image, with y up from the bottom.
  const float fraction_x = (static_cast<float>(pixel.x()) + 0.5F + filter.x()) /
                           model.resolution.x();
  const float fraction_y =
      1.0F - ((static_cast<float>(pixel.y()) + 0.5F + filter.y()) /
              model.resolution.y());
  return {
      model.screen_min.x() + (fraction_x * model.screen_size.x()),
      model.screen_min.y() + (fraction_y * model.screen_size.y()),
  };
}

// A ray in camera space, with a direction of any length.
struct LocalRay {
  // The ray's origin, on the plane z = 0, in meters.
  base::math::Pointf<base::math::Camera> origin;
  // The ray's direction, toward −Z and not normalized. WorldRay normalizes
  // it once.
  base::math::Vectorf<base::math::Camera> direction;
};

// The ray in camera space through `screen`. The ray leaves from the point
// of the lens that `lens`, two uniforms, gives. The model says whether the
// camera is orthographic, a pinhole or a thin lens.
UMBRA_HOST_DEVICE inline LocalRay CameraSpaceRay(
    const CameraModel& model,
    const base::math::Point2f<base::math::Screen>& screen,
    const base::math::Point2f<base::math::UnitSquare>& lens) UMBRA_NONBLOCKING {
  if (model.projection == contract::prim::Projection::kOrthographic) {
    return {
        .origin = {screen.x(), screen.y(), 0.0F},
        .direction = {0.0F, 0.0F, -1.0F},
    };
  }
  // The pinhole ray's direction, toward the screen point on the plane
  // z = −1.
  const base::math::Vectorf<base::math::Camera> pinhole(screen.x(), screen.y(),
                                                        -1.0F);
  if (model.lens_radius <= base::quantity::Meters<float>()) {
    return {.origin = {}, .direction = pinhole};
  }
  const base::math::Point2f<base::math::Lens> disk = ConcentricDisk(lens);
  // A point's coordinates are plain numbers, here in meters.
  const float lens_radius = model.lens_radius.Value();
  const base::math::Pointf<base::math::Camera> origin(
      lens_radius * disk.x(), lens_radius * disk.y(), 0.0F);
  // The ray aims where the pinhole ray meets the plane in focus z = −d, at
  // P = d·pinhole. `pinhole` measures 1 along the axis, not along itself.
  // So d is a multiple of `pinhole` here, not a distance along it.
  const base::math::Pointf<base::math::Camera> in_focus =
      base::math::Pointf<base::math::Camera>() +
      (model.focus_distance.Value() * pinhole);
  return {
      .origin = origin,
      .direction = in_focus - origin,
  };
}

// `local`, cast at `time`, carried into world space. The transform is the
// one the camera of `model` has at `time`.
UMBRA_HOST_DEVICE inline CameraRay WorldRay(
    const CameraModel& model, const LocalRay& local,
    base::quantity::ShutterFraction time) UMBRA_NONBLOCKING {
  // The direction, normalized in camera space. Its z then gives the
  // clipping distances.
  const base::math::Directionf<base::math::Camera> direction =
      base::math::Normalized(local.direction).direction;
  const base::math::Transformf<base::math::Camera, base::math::World>
      camera_to_world = CameraToWorld(model, time);
  // The direction, normalized again in the world. The length before that
  // says how much the transform lengthens a unit vector along the ray.
  // Distances along the ray grow by as much in the world.
  const base::math::Normalization<base::math::World, float> in_world =
      base::math::Normalized(camera_to_world(direction));
  // The clipping planes lie across the camera's axis, measured from the
  // camera's origin.
  const float axial = -direction.z();
  return {
      .origin = camera_to_world(local.origin),
      .direction = in_world.direction,
      .t_min = base::math::ParameterAt(in_world.direction,
                                       in_world.length * model.near / axial),
      .t_max = base::math::ParameterAt(in_world.direction,
                                       in_world.length * model.far / axial),
      .time = time,
  };
}

}  // namespace camera_rays_internal

// The ray that `model` casts through `pixel` of its image, with `samples`:
//
// - The ray passes through the point that the filter offsets from the
//   pixel's center.
// - The ray leaves the point of the lens that the lens samples give, toward
//   the plane in focus.
// - The ray is cast at the time sample's time within the shutter, or at the
//   frame's time without motion blur.
//
// Any pixel is valid, overscan included. The transforms of `model`
// must have an inverse. A transform that flattens the ray gives it no
// direction.
UMBRA_HOST_DEVICE [[nodiscard]] inline CameraRay GenerateRay(
    const CameraModel& model,
    const base::math::Point2i<base::math::Raster>& pixel,
    const CameraSamples& samples) UMBRA_NONBLOCKING {
  using camera_rays_internal::CameraSpaceRay;
  using camera_rays_internal::LocalRay;
  using camera_rays_internal::ScreenPoint;
  using camera_rays_internal::WorldRay;
  UMBRA_EXPECTS(model.samples >= base::quantity::MotionSampleCount(1) &&
                    model.samples.Value() <= kMaxCameraSamples,
                "a camera model holds the motion samples it counts");
  UMBRA_EXPECTS(model.resolution.x() > 0.0F && model.resolution.y() > 0.0F,
                "a pixel belongs to an image that has some");
  UMBRA_EXPECTS(base::math::IsWithinUnit(samples.lens),
                "a point of the lens is mapped from one of the unit square");
  const LocalRay local = CameraSpaceRay(
      model, ScreenPoint(model, pixel, samples.filter), samples.lens);
  const base::quantity::ShutterFraction time =
      model.motion_blur == contract::product::MotionBlur::kEnabled
          ? samples.time
          : model.frame_time;
  const CameraRay ray = WorldRay(model, local, time);
  UMBRA_ENSURES(base::math::IsFinite(ray.origin) &&
                    base::math::IsUnitLength(ray.direction),
                "a camera whose transform has an inverse flattens no ray");
  return ray;
}

}  // namespace umbra::render::backend::camera

UMBRA_ASSUME_NONNULL_END
