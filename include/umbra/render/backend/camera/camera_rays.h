// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rays that a camera casts through the pixels of an image. This file owns
// the pinhole camera, the thin lens, depth of field, and the two projections:
// perspective and orthographic.
//
// The problem. Each pixel shows the light that reaches the camera from one
// small part of the scene. The renderer has to find which part.
//
// The solution. Light reaches a camera along straight lines, and a line can be
// followed both ways. So umbra follows it backward. It casts a ray
// (include/umbra/base/math/ray.h) from the camera out into the scene. The first
// thing that the ray meets is what the pixel sees. A pixel takes many samples,
// and each casts one ray, in three steps:
//
// 1. The pixel, and an offset inside it, give a point of the screen window.
// 2. That point, and a point of the lens, give a ray in camera space.
// 3. The camera's place at the ray's time carries the ray into the world.
//
// The pinhole camera. A pinhole camera is a dark box with a tiny hole in one
// side, and film on the side opposite. Film is the sheet that records light.
// Light from a point of the scene enters by the hole in one straight line. It
// lands on one point of the film, so everything is sharp. From the side:
//
//                                 ● a point of the scene
//                            ◆
//                       ╱    ┃
//        ┃─────────○─────────┃─────────▶ −Z
//        ┃    ╱              ┃
//        ◆                   ┃
//       film      hole     screen window
//
// The screen window. The picture on the film is upside down. A rectangle in
// front of the hole meets the same lines, and there the picture is upright. So
// umbra leaves the film out and uses that rectangle, the screen window. It lies
// at a distance of 1 from the hole.
// include/umbra/render/backend/camera/camera_model.h says how large it is.
//
// The hole is the origin of camera space (include/umbra/base/math/spaces.h). A
// point (s_x, s_y) of the window is s_x to the right of the hole, s_y above it
// and 1 in front of it. The camera looks along −Z, so the ray through that
// point goes along (s_x, s_y, −1).
//
// From a pixel to the window. The pixel at column i and row j has its center
// half a pixel past its corner, at (i + ½, j + ½). The pixel filter moves each
// sample off the center by a small offset (δ_x, δ_y)
// (include/umbra/render/backend/pixel/pixel_filter.h). Dividing by the image's
// resolution, R_w × R_h pixels, says what part of the way across the image the
// sample lies, u, and what part of the way up, v. Rows count down and the
// window's y points up, so v is flipped:
//
//   u = (i + ½ + δ_x) / R_w,   v = 1 − (j + ½ + δ_y) / R_h
//   s = s_min + (u·S_w, v·S_h)
//
// Here s_min is the window's bottom left corner, and S_w × S_h its size. For
// example, the center of pixel (0, 0) of a 4 × 4 image has u = ⅛ and v = ⅞. In
// a window from (−1, −1) to (1, 1), that is the point (−¾, ¾).
//
// The two projections. A projection says how the rays of the pixels lie:
//
//       perspective               orthographic
//             ╱                   ─────────▶
//          ╱
//       ●─────────▶               ─────────▶
//          ╲
//             ╲                   ─────────▶
//
// - In perspective, the rays leave one place and spread. So far things look
//   smaller (include/umbra/base/math/projection.h). The pinhole and the thin
//   lens are perspective cameras.
// - In an orthographic projection, the rays run side by side. A thing has the
//   same size in the image however far away it is. The window is in meters and
//   passes through the origin of camera space. The ray of the point s starts at
//   (s_x, s_y, 0) and goes along (0, 0, −1).
//
// The thin lens. A tiny hole lets in little light, so a real camera has a wide
// opening. Light from one point of the scene then enters all over the opening.
// A lens in the opening bends it back together. The lens can do so for one
// distance at a time, the focus distance d. The points at that distance form
// the plane in focus. A thin lens is a lens treated as a flat disk.
//
// All the light of one point of the film comes from one point P of the plane in
// focus. So the rays of one point of the window start all over the lens, and
// cross at P:
//
//   lens ●           ┊           ╱
//        ┃   ╲       ┊       ╱
//        ┃       ╲   ┊   ╱
//        ●───────────◆───────────
//        ┃       ╱   ┊ P ╲
//        ┃   ╱       ┊       ╲
//        ●           ┊           ╲
//              plane in focus
//
// The line through the lens's center is not bent. So P lies where the pinhole's
// ray meets the plane in focus. Each ray then takes two steps:
//
// 1. Pick a point of the lens at random. With r the lens's radius in meters,
//    and ξ a random point of a disk of radius 1, it is (r·ξ_x, r·ξ_y, 0).
// 2. Aim from there at P:
//
//   P = d·(s_x, s_y, −1)
//
// For example, a lens of radius 0.5 m is focused at 10 m. The ray from the
// lens's right edge, for the middle of the window, starts at (0.5, 0, 0) and
// aims at (0, 0, −10).
//
// Depth of field. A thing in the plane in focus is sharp, since the rays of one
// point of the window meet there. Nearer or farther, they are apart. The pixel
// then averages a small disk of the scene, and the thing looks blurred. Depth
// of field is the range of distances where the disk is too small to notice.
//
// Take an opening 25 mm across, focused at 2 m, and a point 4 m away. The lines
// from that point to the opening form a cone. The plane in focus cuts the cone
// halfway, where it is half as wide. So the point blurs over a circle 12.5 mm
// across on that plane, its circle of confusion. A smaller opening gives a
// smaller circle, and so a deeper range that looks sharp.
//
// Even points on the lens. Every part of the lens lets in light alike, so every
// part has to be picked as often as any other of its size. The density of the
// points is 1 / (π r²) per m² everywhere on the lens
// (include/umbra/render/backend/density/density.h). But random numbers come in
// pairs spread evenly over a square, not over a disk. The concentric mapping of
// Shirley and Chiu turns the square into the disk. Each square around the
// center becomes a circle:
//
//    ┌─────────┐              ╭───────╮
//    │ ┌─────┐ │             ╱  ╭───╮  ╲
//    │ │  ●  │ │   ─────▶   │   │ ● │   │
//    │ └─────┘ │             ╲  ╰───╯  ╱
//    └─────────┘              ╰───────╯
//
// A square that reaches a from the center has the area 4a², and its circle πa².
// The circle has π/4 of the square's area whatever a is, so no ring of the disk
// gets more than its share of points. Neighbors in the square stay neighbors in
// the disk. So samples that are well spread stay well spread
// (include/umbra/render/backend/sampler/sampler.h).
//
// The clipping range. The camera sees only what lies between two planes across
// its axis, at the near distance n and the far distance f. A slanted ray goes
// farther than n to reach the near plane. Let ω be its direction in camera
// space, of length 1. For each meter that the ray goes, it advances only −ω_z
// meters along the axis. So it reaches the planes after
//
//   n / (−ω_z)   and   f / (−ω_z)
//
// For n = 1 m and ω_z = −0.5, that is 2 m. The camera's transform may stretch
// lengths, so the distance in the world is this one times the stretch along ω.
//
// Time. A camera's shutter is open for a while, and what moves meanwhile blurs
// (include/umbra/render/frontend/delegate/motion.h). Each ray has a time τ,
// from 0 when the shutter opens to 1 when it closes. With motion blur, τ is a
// random number. Without, it is the time of the frame itself for every ray.
//
// The camera may move too. The model holds its transform at K equally spaced
// times, the motion samples. At τ, each of the transform's 16 numbers is
// interpolated between the samples before and after:
//
//   M = (1 − λ) Mₖ + λ Mₖ₊₁,   k = ⌊τ (K − 1)⌋,   λ = τ (K − 1) − k
//
// with k at most K − 2. For K = 3 and τ = 0.75, τ (K − 1) is 1.5. So k = 1 and
// λ = 0.5: halfway from the second sample to the third. This is exact for a
// camera that moves without turning. For one that turns, the ray's origin
// follows a straight line instead of an arc. More samples make that error
// smaller. The ray's direction is brought back to length 1.
//
// GenerateRay is single-source (include/umbra/base/core/single_source.h). It
// runs on the hot path, for every sample, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Peter Shirley and Kenneth Chiu, "A Low Distortion Map Between Disk and
//   Square", Journal of Graphics Tools 2(3), 1997,
//   doi:10.1080/10867651.1997.10487479; the concentric map. umbra uses its
//   compact form with a signed radius. That form has one branch for the wedges
//   where |x| > |y| and one for the others, rather than four.
// - Robert L. Cook, Thomas Porter and Loren Carpenter, "Distributed Ray
//   Tracing", Computer Graphics 18(3) (Proceedings of SIGGRAPH 84), 1984,
//   doi:10.1145/964965.808590; the sections on depth of field and motion blur:
//   each ray samples the lens and the shutter.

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

// The most motion samples that a camera model holds. The number is fixed, so
// the model has a fixed size, and a GPU reads it as the host writes it.
inline constexpr std::size_t kMaxCameraSamples = 16;

// A camera as GenerateRay reads it, for one render product. The model is
// plain data in float. The host derives everything in it once, from the
// camera and the frame. So each ray costs only its own arithmetic.
struct CameraModel {
  // Whether the rays fan out from the lens or run parallel to the axis.
  contract::prim::Projection projection =
      contract::prim::Projection::kPerspective;
  // The camera-to-world transforms, one per motion sample. The first
  // `samples` of them are the camera's, equally spaced over the shutter.
  std::array<base::math::Transformf<base::math::Camera, base::math::World>,
             kMaxCameraSamples>
      camera_to_world{};
  // How many of camera_to_world are the camera's, from 1 to
  // kMaxCameraSamples.
  base::quantity::MotionSampleCount samples{1};
  // The resolution of the image, R_w × R_h, in pixels, as floats.
  base::math::Vector2f<base::math::Raster> resolution;
  // The bottom left of the screen window. It has no unit for a perspective
  // camera, whose window lies at a distance of 1. It is in meters for an
  // orthographic camera.
  base::math::Point2f<base::math::Screen> screen_min;
  // The screen window's width and height, in the units of screen_min.
  base::math::Vector2f<base::math::Screen> screen_size;
  // The radius r of the lens, or 0 for a pinhole.
  base::quantity::Meters<float> lens_radius{0.0F};
  // The distance d from the lens to the plane in focus, along the camera's
  // −Z axis. GenerateRay reads it only when lens_radius is positive.
  base::quantity::Meters<float> focus_distance{0.0F};
  // The near clipping distance n, along the camera's −Z axis.
  base::quantity::Meters<float> near{0.0F};
  // The far clipping distance f, along the camera's −Z axis.
  base::quantity::Meters<float> far{0.0F};
  // Whether each ray takes its time from its time sample or from the frame.
  contract::product::MotionBlur motion_blur =
      contract::product::MotionBlur::kEnabled;
  // When the frame is within the shutter. Every ray is cast at this time
  // without motion blur.
  base::quantity::ShutterFraction frame_time{0.0F};
  // How bright the camera records light: 2 doubles it. It is finite and
  // positive. It scales the light of every sample
  // (include/umbra/render/backend/pixel/accumulation.h), and no ray reads it.
  // NOLINTNEXTLINE(custom-umbra-unit-field): a linear scale has no unit.
  float exposure_scale = 1.0F;
};
// A GPU program reads the model's bytes as the host writes them, so the
// size is fixed.
static_assert(sizeof(CameraModel) == 1084);

// The projection of `camera` from camera space to NDC, with the aperture
// conformed to `image`. The screen window runs from (0, 0) at its top left to
// (1, 1) at its bottom right, and z from 0 at the near plane to 1 at the far
// one. z grows evenly with distance for an orthographic camera only.
//
// A render product's file carries world-to-camera times this projection, as
// OpenEXR's worldToNDC. With it, a compositor, the program that combines
// images, finds where a point of the world lands in the image. The lens plays
// no part: NDC is the pinhole's.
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
  // Where the ray leaves the lens: two uniforms, random numbers spread evenly
  // over [0, 1). The concentric mapping turns them into a point of the lens.
  base::math::Point2f<base::math::UnitSquare> lens;
  // When the ray is cast: a uniform, taken as the fraction of the shutter.
  base::quantity::ShutterFraction time{0.0F};
};

// A ray in world space, in meters.
struct CameraRay {
  // Where the ray leaves the camera: the lens point for a thin lens, the
  // lens's center for a pinhole, or the screen point for an orthographic
  // camera.
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of length 1. So the ray parameter t is a distance in
  // meters (include/umbra/base/math/ray.h).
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

// The point of the disk of radius 1 that the concentric mapping gives
// `uniform`, a point of [0, 1)². Points spread evenly over the square land
// spread evenly over the disk.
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
  // The diagonals cut the square into four wedges. In the right one, x is how
  // far out the point's square reaches, which is the circle's radius r. The
  // angle φ from +X grows evenly up the side, from −45° to 45° (π/4):
  //
  //   |x| > |y|:   r = x,   φ = (π/4)(y/x)
  //   otherwise:   r = y,   φ = π/2 − (π/4)(x/y)
  //
  // For example, (1, ½) gives r = 1 and φ = 22.5°. The top wedge measures from
  // +Y. In the left and bottom wedges r is negative, which carries the point
  // through the center to its own side.
  const bool wide = std::fabs(across) > std::fabs(down);
  const float radius = wide ? across : down;
  const base::quantity::Radians<float> angle(
      wide ? kQuarterPi * (down / across)
           : (2.0F * kQuarterPi) - (kQuarterPi * (across / down)));
  return {radius * base::math::Cos(angle), radius * base::math::Sin(angle)};
}

// The camera-to-world transform of `model` at `time`, τ. It is interpolated,
// number by number, between the motion samples before and after `time`.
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

// The point s of the screen window that a sample sees. The sample lies at the
// offset `filter` from the center of `pixel`.
UMBRA_HOST_DEVICE inline base::math::Point2f<base::math::Screen> ScreenPoint(
    const CameraModel& model,
    const base::math::Point2i<base::math::Raster>& pixel,
    const base::math::Vector2f<base::math::Raster>& filter) UMBRA_NONBLOCKING {
  // u and v: how far across the image the sample lies, and how far up.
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
  // The ray's direction, toward −Z. WorldRay brings its length to 1.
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
  // The ray aims at P = d·pinhole, on the plane in focus. `pinhole` goes 1
  // along the axis, and is longer than 1 when it slants. So d counts how many
  // times `pinhole` is taken, and is not the distance to P.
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
  // The direction ω, of length 1 in camera space.
  const base::math::Directionf<base::math::Camera> direction =
      base::math::Normalized(local.direction).direction;
  const base::math::Transformf<base::math::Camera, base::math::World>
      camera_to_world = CameraToWorld(model, time);
  // The transform may change the direction's length, so it is brought back to
  // 1. The length it had says how much the transform stretches distances along
  // the ray.
  const base::math::Normalization<base::math::World, float> in_world =
      base::math::Normalized(camera_to_world(direction));
  // −ω_z: how far each meter of the ray advances along the camera's axis.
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

// The ray that `model` casts through `pixel` of its image, with `samples`. The
// file's description says how each sample places it.
//
// Any pixel is valid, one outside the image included. The transforms of
// `model` must have an inverse. One without may flatten the ray's direction to
// nothing.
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
