// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the camera's rays. GenerateRay must cast the rays that the geometry
// of the camera predicts
// (include/umbra/render/backend/camera/camera_rays.h).
//
// The tests use a camera whose numbers make the right answers easy to work out:
//
// - its focal length is 1, so its screen window is as large as its film, which
//   USD calls the aperture;
// - its samples lie at the corners of pixels. So the rays of the image's corner
//   pixels go through the corners of the window.
//
// The tests check each part of the camera by what defines it:
//
// - the conformed aperture, by where the image's corners look;
// - the step from pixel to window, by single rays. That covers the flip of y
//   and the aperture offset;
// - the clipping range, by a slanted ray going farther to reach the planes;
// - the thin lens, by every ray of one point of the image meeting at one point
//   of the plane in focus. That is what being in focus means;
// - the points of the lens, by counting how many rays leave from each part of
//   it (tests/render/backend/integrator/chi_square.h);
// - the shutter, by where the camera stands at a time;
// - the camera's transform, by directions of length 1 in the world, and by
//   distances that stretch as the transform stretches lengths.
//
// Property tests check what must hold for every input, not only for the camera
// above. They draw their inputs at random from the domains of
// tests/render/backend/camera/camera_domains.h and
// tests/base/math/property_domains.h:
//
// - The concentric mapping, which turns a square of random numbers into the
//   disk of the lens, never leaves the disk.
// - The concentric mapping keeps areas in proportion. The square has area 1 and
//   the disk π. So a small piece of the square has to become a piece of the
//   disk π times as large, wherever it lies. If one part of the lens got more
//   than its share of rays, the blur of depth of field would be wrong.
// - GenerateRay gives a direction of length 1. Only then is a distance along
//   the ray in meters.
// - The ray's clipping distances are where it crosses the near and the far
//   plane. The point at t_min lies at the near distance along the camera's
//   axis, and the point at t_max at the far distance. That holds for the rays
//   of a lens as for those of a pinhole, whatever the transform stretches.

#include "umbra/render/backend/camera/camera_rays.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

#include "camera_domains.h"
#include "chi_square.h"
#include "property_domains.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/backend/camera/camera_model.h"

namespace umbra::render::backend::camera {
namespace {

// A length of a camera, in meters, in double as render data holds it.
using Meters = base::quantity::Meters<double>;

// A camera's transform, in double as render data holds it.
using CameraToWorld =
    base::math::Transformd<base::math::Camera, base::math::World>;

// The identity, translated by `x_offset` meters along +X.
constexpr CameraToWorld TranslatedX(double x_offset) {
  return CameraToWorld::Translation(x_offset, 0.0, 0.0);
}

// A camera that does not move: one motion sample, at the origin, unrotated.
constexpr std::array<CameraToWorld, 1> kStill{};

// A perspective camera at the origin, looking down −Z, with a pinhole. Its
// aperture is 2 m by 1 m, and its focal length is 1 m. So its screen window, at
// a distance of 1, is 2 by 1.
contract::prim::Camera PinholeCamera(
    std::span<const CameraToWorld> camera_to_world = kStill) {
  return {
      .id = contract::prim::CameraId{0},
      .path = "/cam",
      .projection = contract::prim::Projection::kPerspective,
      .camera_to_world = camera_to_world,
      .focal_length = Meters(1.0),
      .aperture = {Meters(2.0), Meters(1.0)},
      .aperture_offset = {Meters(0.0), Meters(0.0)},
      .clipping_range = {Meters(0.5), Meters(100.0)},
      .f_stop = 0.0,
      .focus_distance = Meters(0.0),
      .exposure_scale = 1.0F,
  };
}

// An image of `resolution`, with every pixel in its data window.
contract::product::Image ImageOf(
    std::array<std::int32_t, 2> resolution,
    contract::product::AspectRatioConformPolicy policy) {
  return {
      .resolution = resolution,
      .window =
          {
              .first = {0, 0},
              .end = {resolution.at(0), resolution.at(1)},
          },
      .pixel_aspect_ratio = 1.0F,
      .aspect_ratio_conform_policy = policy,
  };
}

// The frame parameters of `image`, with motion blur and depth of field.
contract::product::FrameParameters FrameOf(
    const contract::product::Image& image) {
  return {
      .shutter = {},
      .camera = contract::prim::CameraId{0},
      .image = image,
      .motion_blur = contract::product::MotionBlur::kEnabled,
      .depth_of_field = contract::product::DepthOfField::kEnabled,
      .samples_per_pixel = base::quantity::SampleCount(1),
      .vars = {},
  };
}

// The samples of a pixel's top left corner, at the lens's center and the
// shutter's middle.
constexpr CameraSamples kTopLeft{
    .filter = {-0.5F, -0.5F},
    .lens = {0.5F, 0.5F},
    .time = base::quantity::ShutterFraction(0.5F),
};
// The samples of a pixel's bottom right corner, at the lens's center and
// the shutter's middle.
constexpr CameraSamples kBottomRight{
    .filter = {0.5F, 0.5F},
    .lens = {0.5F, 0.5F},
    .time = base::quantity::ShutterFraction(0.5F),
};

// The three numbers of a world point or direction, as a test expects them.
using Numbers = std::array<float, 3>;

// Expects the numbers of `actual`, a world point or direction, to equal
// `expected` within float rounding.
template <typename Value>
void ExpectVector(const Value& actual, const Numbers& expected) {
  EXPECT_NEAR(actual.x(), expected.at(0), 1e-6F);
  EXPECT_NEAR(actual.y(), expected.at(1), 1e-6F);
  EXPECT_NEAR(actual.z(), expected.at(2), 1e-6F);
}

// The numbers of (`x`, `y`, `z`) normalized.
Numbers Unit(float x, float y, float z) {
  const base::math::Directionf<base::math::World> unit =
      base::math::Normalized(base::math::Vectorf<base::math::World>(x, y, z))
          .direction;
  return {unit.x(), unit.y(), unit.z()};
}

// The ray of `samples` at pixel (`column`, `row`) of `frame`.
CameraRay RayAt(const contract::prim::Camera& camera,
                const contract::product::FrameParameters& frame,
                std::int32_t column, std::int32_t row,
                const CameraSamples& samples) {
  return GenerateRay(MakeCameraModel(camera, frame), {column, row}, samples);
}

// Expects the corners of an image of `resolution`, conformed by `policy`,
// to meet the corners of a screen window `width` by `height`.
void ExpectCorners(std::array<std::int32_t, 2> resolution,
                   contract::product::AspectRatioConformPolicy policy,
                   float width, float height) {
  const contract::product::FrameParameters frame =
      FrameOf(ImageOf(resolution, policy));
  const CameraRay top_left = RayAt(PinholeCamera(), frame, 0, 0, kTopLeft);
  const CameraRay bottom_right =
      RayAt(PinholeCamera(), frame, resolution.at(0) - 1, resolution.at(1) - 1,
            kBottomRight);

  ExpectVector(top_left.origin, Numbers{0.0F, 0.0F, 0.0F});
  ExpectVector(top_left.direction, Unit(-0.5F * width, 0.5F * height, -1.0F));
  ExpectVector(bottom_right.direction,
               Unit(0.5F * width, -0.5F * height, -1.0F));
}

// The image's center sees along the axis. So the screen window is centered
// on the axis, and the pixel-to-screen mapping is not shifted by half a
// pixel.
TEST(GenerateRayTest, LooksDownTheAxisAtTheCenter) {
  // The center of a 4 × 4 image is the corner between pixels 1 and 2.
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));

  const CameraRay ray = RayAt(PinholeCamera(), frame, 1, 1, kBottomRight);

  ExpectVector(ray.origin, Numbers{0.0F, 0.0F, 0.0F});
  ExpectVector(ray.direction, {0.0F, 0.0F, -1.0F});
}

// Expand grows the aperture's height to match a taller image. The 2 by 1
// aperture over a square image grows to 2 by 2.
TEST(GenerateRayTest, ExpandsTheApertureToATallerImage) {
  ExpectCorners({4, 4},
                contract::product::AspectRatioConformPolicy::kExpandAperture,
                2.0F, 2.0F);
}

// Expand grows the aperture's width to match a wider image. The 2 by 1
// aperture over an image 4 times as wide as high grows to 4 by 1.
TEST(GenerateRayTest, ExpandsTheApertureToAWiderImage) {
  ExpectCorners({8, 2},
                contract::product::AspectRatioConformPolicy::kExpandAperture,
                4.0F, 1.0F);
}

// Crop shrinks the aperture's width to match a taller image. The 2 by 1
// aperture over a square image shrinks to 1 by 1.
TEST(GenerateRayTest, CropsTheApertureToATallerImage) {
  ExpectCorners({4, 4},
                contract::product::AspectRatioConformPolicy::kCropAperture,
                1.0F, 1.0F);
}

// Crop shrinks the aperture's height to match a wider image. The 2 by 1
// aperture over an image 4 times as wide as high shrinks to 2 by 0.5.
TEST(GenerateRayTest, CropsTheApertureToAWiderImage) {
  ExpectCorners({8, 2},
                contract::product::AspectRatioConformPolicy::kCropAperture,
                2.0F, 0.5F);
}

// Adjust width sets the width from the image, whether that grows or
// shrinks it. The height stays 1. Over an 8 × 2 image the width grows to
// 4, and over a 4 × 4 image the width shrinks to 1.
TEST(GenerateRayTest, AdjustsTheAperturesWidth) {
  ExpectCorners(
      {8, 2}, contract::product::AspectRatioConformPolicy::kAdjustApertureWidth,
      4.0F, 1.0F);
  ExpectCorners(
      {4, 4}, contract::product::AspectRatioConformPolicy::kAdjustApertureWidth,
      1.0F, 1.0F);
}

// Adjust height sets the height from the image, whether that grows or
// shrinks it. The width stays 2. Over an 8 × 2 image the height shrinks to
// 0.5, and over a 4 × 4 image the height grows to 2.
TEST(GenerateRayTest, AdjustsTheAperturesHeight) {
  ExpectCorners(
      {8, 2},
      contract::product::AspectRatioConformPolicy::kAdjustApertureHeight, 2.0F,
      0.5F);
  ExpectCorners(
      {4, 4},
      contract::product::AspectRatioConformPolicy::kAdjustApertureHeight, 2.0F,
      2.0F);
}

// Adjust pixel aspect ratio keeps the aperture, and the pixels take up the
// difference. So the corners of an 8 × 2 image see the aperture's own
// corners.
TEST(GenerateRayTest, KeepsTheApertureWhenThePixelsAdjust) {
  ExpectCorners(
      {8, 2},
      contract::product::AspectRatioConformPolicy::kAdjustPixelAspectRatio,
      2.0F, 1.0F);
}

// Adjust pixel aspect ratio reshapes the pixels to fit the aperture. An
// aperture of aspect 2 over 8 × 2 pixels makes each pixel half as wide as
// it is high.
TEST(ConformApertureTest, AdjustsThePixelAspectRatio) {
  const contract::product::ConformedAperture conformed = ConformAperture(
      {Meters(2.0), Meters(1.0)}, {8, 2}, 1.0,
      contract::product::AspectRatioConformPolicy::kAdjustPixelAspectRatio);

  EXPECT_DOUBLE_EQ(conformed.pixel_aspect_ratio, 0.5);
}

// The pixel aspect ratio enters the image's aspect ratio. Pixels twice as
// wide as high make a 4 × 4 image twice as wide as high. So the expanded
// aperture stays 2 by 1.
TEST(GenerateRayTest, TakesThePixelAspectRatio) {
  contract::product::Image image = ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture);
  image.pixel_aspect_ratio = 2.0F;

  const CameraRay ray = RayAt(PinholeCamera(), FrameOf(image), 0, 0, kTopLeft);

  ExpectVector(ray.direction, Unit(-1.0F, 0.5F, -1.0F));
}

// The aperture offset shifts the screen window without turning the camera.
// The center of an 8 × 2 image, the bottom right of pixel (3, 0), looks at
// the offset itself.
TEST(GenerateRayTest, ShiftsByTheApertureOffset) {
  contract::prim::Camera camera = PinholeCamera();
  camera.aperture_offset = {Meters(0.5), Meters(0.25)};
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {8, 2},
      contract::product::AspectRatioConformPolicy::kAdjustPixelAspectRatio));

  const CameraRay ray = RayAt(camera, frame, 3, 0, kBottomRight);

  ExpectVector(ray.direction, Unit(0.5F, 0.25F, -1.0F));
}

// The clipping planes lie across the axis, so a slanted ray goes farther to
// reach them. The ray through the center of a 4 × 4 image runs along the axis,
// and the ray through its corner is slanted.
TEST(GenerateRayTest, ClipsToTheClippingRange) {
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));

  const CameraRay center = RayAt(PinholeCamera(), frame, 1, 1, kBottomRight);
  const CameraRay corner = RayAt(PinholeCamera(), frame, 0, 0, kTopLeft);

  EXPECT_FLOAT_EQ(center.t_min.Value(), 0.5F);
  EXPECT_FLOAT_EQ(center.t_max.Value(), 100.0F);
  // The corner's ray goes along (−1, 1, −1), which is √3 long and advances 1
  // along the axis. So the planes are √3 times as far along this ray.
  EXPECT_FLOAT_EQ(corner.t_min.Value(), 0.5F * std::sqrt(3.0F));
  EXPECT_FLOAT_EQ(corner.t_max.Value(), 100.0F * std::sqrt(3.0F));
}

// An orthographic ray leaves from its screen point, in meters, parallel to
// the axis. The case is the top left corner of a 4 by 1 window, expanded
// from 2 by 1 to an 8 × 2 image.
TEST(GenerateRayTest, ProjectsOrthographically) {
  contract::prim::Camera camera = PinholeCamera();
  camera.projection = contract::prim::Projection::kOrthographic;
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {8, 2}, contract::product::AspectRatioConformPolicy::kExpandAperture));

  const CameraRay ray = RayAt(camera, frame, 0, 0, kTopLeft);

  ExpectVector(ray.origin, {-2.0F, 0.5F, 0.0F});
  ExpectVector(ray.direction, {0.0F, 0.0F, -1.0F});
  EXPECT_FLOAT_EQ(ray.t_min.Value(), 0.5F);
}

// A camera with a thin lens of f-number 1 and focal length 1, so of radius
// 0.5, focused at 10.
contract::prim::Camera LensCamera() {
  contract::prim::Camera camera = PinholeCamera();
  camera.f_stop = 1.0;
  camera.focus_distance = Meters(10.0);
  return camera;
}

// A thin-lens ray leaves its lens point and aims at the point in focus. A
// ray from the lens's edge leaves at r = F / (2N) = 0.5 from the center. It
// aims at the axis's point in focus, 10 m away.
TEST(GenerateRayTest, LeavesTheLensForThePointInFocus) {
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));
  // The lens's edge on +X.
  const CameraSamples samples{
      .filter = {0.5F, 0.5F},
      .lens = {1.0F, 0.5F},
      .time = base::quantity::ShutterFraction(0.5F),
  };

  const CameraRay ray = RayAt(LensCamera(), frame, 1, 1, samples);

  ExpectVector(ray.origin, {0.5F, 0.0F, 0.0F});
  ExpectVector(ray.direction, Unit(-0.5F, 0.0F, -10.0F));
}

// Every lens ray of a pixel meets the plane in focus at one point, the
// pinhole ray's point. That is the defining property of focus: what lies
// there is sharp. Three lens samples of a corner pixel show it.
TEST(GenerateRayTest, FocusesEveryLensSampleOnOnePoint) {
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));

  for (const base::math::Point2f<base::math::UnitSquare>& lens : {
           base::math::Point2f<base::math::UnitSquare>(0.1F, 0.2F),
           base::math::Point2f<base::math::UnitSquare>(0.9F, 0.4F),
           base::math::Point2f<base::math::UnitSquare>(0.3F, 0.95F),
       }) {
    const CameraSamples samples{
        .filter = {-0.5F, -0.5F},
        .lens = lens,
        .time = base::quantity::ShutterFraction(0.5F),
    };
    const CameraRay ray = RayAt(LensCamera(), frame, 0, 0, samples);
    // The pinhole ray of the corner, (-1, 1, -1), meets the plane in focus at
    // (-10, 10, -10).
    const base::quantity::Meters<float> distance(-10.0F / ray.direction.z());
    ExpectVector(ray.origin + (distance * ray.direction),
                 {-10.0F, 10.0F, -10.0F});
  }
}

// With depth of field disabled, the lens is a pinhole. A ray with a lens
// sample at the lens's edge still leaves from the lens's center.
TEST(GenerateRayTest, IsAPinholeWithoutDepthOfField) {
  contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));
  frame.depth_of_field = contract::product::DepthOfField::kDisabled;
  const CameraSamples samples{
      .filter = {0.5F, 0.5F},
      .lens = {1.0F, 0.5F},
      .time = base::quantity::ShutterFraction(0.5F),
  };

  const CameraRay ray = RayAt(LensCamera(), frame, 1, 1, samples);

  ExpectVector(ray.origin, Numbers{0.0F, 0.0F, 0.0F});
  ExpectVector(ray.direction, {0.0F, 0.0F, -1.0F});
}

// The motion samples of a camera that moves from x = 0 when the shutter
// opens to x = 2 when it closes.
constexpr std::array<CameraToWorld, 2> kMoving{
    TranslatedX(0.0),
    TranslatedX(2.0),
};

// The camera's transform interpolates its motion samples at the ray's
// time. A quarter of the way through the shutter, the camera is a quarter
// of the way from its first motion sample to its second.
TEST(GenerateRayTest, MovesWithTheCameraOverTheShutter) {
  contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));
  frame.shutter = {
      .open = base::quantity::FrameOffset(-0.5),
      .close = base::quantity::FrameOffset(0.5),
  };
  CameraSamples samples = kBottomRight;
  samples.time = base::quantity::ShutterFraction(0.25F);

  const CameraRay ray = RayAt(PinholeCamera(kMoving), frame, 1, 1, samples);

  ExpectVector(ray.origin, {0.5F, 0.0F, 0.0F});
  EXPECT_FLOAT_EQ(ray.time.Value(), 0.25F);
}

// Without motion blur, every ray is cast at the frame's own time within
// the shutter. The frame lies a quarter of the way into the shutter, so a
// time sample of 0.9 still gives a time of 0.25.
TEST(GenerateRayTest, StaysAtTheFrameWithoutMotionBlur) {
  contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));
  // The frame is a quarter of the way into the shutter.
  frame.shutter = {
      .open = base::quantity::FrameOffset(-0.25),
      .close = base::quantity::FrameOffset(0.75),
  };
  frame.motion_blur = contract::product::MotionBlur::kDisabled;
  CameraSamples samples = kBottomRight;
  samples.time = base::quantity::ShutterFraction(0.9F);

  const CameraRay ray = RayAt(PinholeCamera(kMoving), frame, 1, 1, samples);

  ExpectVector(ray.origin, {0.5F, 0.0F, 0.0F});
  EXPECT_FLOAT_EQ(ray.time.Value(), 0.25F);
}

// A scaled camera's world direction is normalized again. The clipping
// distances scale with the transform, so they stay distances in the world.
TEST(GenerateRayTest, GivesWorldDirectionsOfUnitLength) {
  // A camera scaled by 2: its clipping range is twice as far in the world.
  const std::array<CameraToWorld, 1> camera_to_world{
      CameraToWorld::Scaling(2.0, 2.0, 2.0)};
  const contract::product::FrameParameters frame = FrameOf(ImageOf(
      {4, 4}, contract::product::AspectRatioConformPolicy::kExpandAperture));

  const CameraRay ray =
      RayAt(PinholeCamera(camera_to_world), frame, 1, 1, kBottomRight);

  ExpectVector(ray.direction, {0.0F, 0.0F, -1.0F});
  EXPECT_FLOAT_EQ(ray.t_min.Value(), 1.0F);
}

// A thin lens of radius 1 m, focused 1 m away, at the world's origin. Its
// rays leave from the points of the lens that their lens samples give. Those
// points are the lens's own coordinates, for the chi-square test below.
CameraModel UnitLens() {
  return {
      .resolution = {1.0F, 1.0F},
      .screen_min = {-1.0F, -1.0F},
      .screen_size = {2.0F, 2.0F},
      .lens_radius = base::quantity::Meters<float>(1.0F),
      .focus_distance = base::quantity::Meters<float>(1.0F),
      .near = base::quantity::Meters<float>(0.1F),
      .far = base::quantity::Meters<float>(10.0F),
      .motion_blur = contract::product::MotionBlur::kDisabled,
  };
}

// Every part of the lens sends out its share of the rays. A million rays leave
// from points of the lens. A grid of 32 × 32 cells covers the square around the
// lens, and the test counts the points in each cell. The chi-square test of
// tests/render/backend/integrator/chi_square.h compares the counts with those
// of points spread evenly over a disk of radius 1. The disk's area is π m², so
// their density is 1/π per m² inside it, and 0 outside. A mapping that crowded
// the center fails, as one that used a uniform number as the distance from the
// center would. So does a mapping that left a gap.
TEST(GenerateRayTest, SamplesTheLensUniformly) {
  const CameraModel lens = UnitLens();
  const auto sampler =
      [&lens](const base::math::Point2f<base::math::UnitSquare>& uniforms) {
        const CameraRay ray = GenerateRay(lens, {0, 0}, {.lens = uniforms});
        return integrator::testing::ChartPoint(
            static_cast<double>(ray.origin.x()),
            static_cast<double>(ray.origin.y()));
      };
  const auto density = [](const integrator::testing::ChartPoint& point) {
    using integrator::testing::ChartDensity;
    return (point.x() * point.x()) + (point.y() * point.y()) <= 1.0
               ? ChartDensity(std::numbers::inv_pi_v<float>)
               : ChartDensity();
  };
  EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density,
                                                  {
                                                      .min = {-1.0, -1.0},
                                                      .max = {1.0, 1.0},
                                                      .columns = 32,
                                                      .rows = 32,
                                                  },
                                                  1000000));
}

// How far outside the disk of radius 1 the concentric mapping may place a
// point, in ulps of 1. An ulp of 1 is the gap between 1 and the next float.
// The point's radius, cosine and sine are each rounded, so a point of the rim
// may land a little outside.
constexpr float kDiskUlps = 4.0F;

// The property: the point of the lens at `across` and `down` lies within
// the disk of radius 1. The test draws both from [0, 1), its ends included.
void MapsIntoTheUnitDisk(float across, float down) {
  const base::math::Point2f<base::math::Lens> point =
      camera_rays_internal::ConcentricDisk({across, down});
  EXPECT_LE(base::math::Length(point - base::math::Point2f<base::math::Lens>()),
            1.0F + (kDiskUlps * std::numeric_limits<float>::epsilon()))
      << point.x() << ", " << point.y();
}
FUZZ_TEST(ConcentricDiskTest, MapsIntoTheUnitDisk)
    .WithDomains(base::math::testing::Uniforms(),
                 base::math::testing::Uniforms());

// The side of the small squares that the area property maps to the lens.
constexpr float kCellSide = 1.0F / 64.0F;
// How many points the area property maps along each side of a small square.
constexpr int kPointsPerSide = 64;

// How far the area on the lens may be from π times the square's area, as a
// fraction of it. The sides of the piece of the lens are curves, and the test
// follows them by short straight lines between the mapped points. A straight
// line cuts off the bulge of the curve. The fraction of the area lost that way
// is about 1 / kPointsPerSide², near the disk's center as anywhere else.
// Rounding the points to floats adds 10⁻⁵.
constexpr double kAreaTolerance = 1e-3;

// A point of the unit square.
using Uniforms = base::math::Point2f<base::math::UnitSquare>;
// A step along the unit square.
using UniformStep = base::math::Vector2f<base::math::UnitSquare>;

// A point on the outline of the small square whose corner nearest to (0, 0) is
// `corner`. The point is `step` points along the outline, counterclockwise from
// that corner.
Uniforms CellBoundary(const Uniforms& corner, int step) {
  const int side = step / kPointsPerSide;
  const float along = kCellSide * static_cast<float>(step % kPointsPerSide) /
                      static_cast<float>(kPointsPerSide);
  const std::array<Uniforms, 4> starts{
      corner, corner + UniformStep(kCellSide, 0.0F),
      corner + UniformStep(kCellSide, kCellSide),
      corner + UniformStep(0.0F, kCellSide)};
  const std::array<UniformStep, 4> directions{
      UniformStep(1.0F, 0.0F), UniformStep(0.0F, 1.0F),
      UniformStep(-1.0F, 0.0F), UniformStep(0.0F, -1.0F)};
  return starts.at(static_cast<std::size_t>(side)) +
         (along * directions.at(static_cast<std::size_t>(side)));
}

// The point of the lens that the concentric mapping gives `uniforms`, in
// double.
base::math::Point2d<base::math::Lens> LensPoint(const Uniforms& uniforms) {
  const base::math::Point2f<base::math::Lens> point =
      camera_rays_internal::ConcentricDisk(uniforms);
  return {static_cast<double>(point.x()), static_cast<double>(point.y())};
}

// The area of the piece of the lens that the small square at `corner` becomes.
// The shoelace formula finds the area inside an outline of points. It cuts the
// inside into triangles, each between the first point and two neighbors on the
// outline. Two sides of a triangle, (x₁, y₁) and (x₂, y₂), give twice its area:
// x₁·y₂ − y₁·x₂. The sum of them all is twice the area.
double ImageArea(const Uniforms& corner) {
  constexpr int kPoints = 4 * kPointsPerSide;
  const base::math::Point2d<base::math::Lens> origin =
      LensPoint(CellBoundary(corner, 0));
  double twice_area = 0.0;
  for (int step = 0; step < kPoints; ++step) {
    const base::math::Vector2d<base::math::Lens> from =
        LensPoint(CellBoundary(corner, step)) - origin;
    const base::math::Vector2d<base::math::Lens> to =
        LensPoint(CellBoundary(corner, (step + 1) % kPoints)) - origin;
    twice_area += (from.x() * to.y()) - (from.y() * to.x());
  }
  return 0.5 * twice_area;
}

// The property: the square of uniforms at `across` and `down`, of side
// kCellSide, becomes a piece of the lens of π times its area. That holds at the
// disk's center and at its rim too.
void PreservesArea(float across, float down) {
  const Uniforms corner(across * (1.0F - kCellSide), down * (1.0F - kCellSide));
  const double expected =
      std::numbers::pi * static_cast<double>(kCellSide * kCellSide);
  EXPECT_NEAR(ImageArea(corner), expected, kAreaTolerance * expected);
}
FUZZ_TEST(ConcentricDiskTest, PreservesArea)
    .WithDomains(base::math::testing::Uniforms(),
                 base::math::testing::Uniforms());

// How far from 1 the length of a ray's direction may be, in ulps of 1. The last
// step of the direction divides it by its length, in float, which rounds.
constexpr float kUnitLengthUlps = 4.0F;

// The property: the ray of `model` through the pixel at `column` and `row`
// with `samples` has a direction of unit length. The fuzz test draws every
// camera model, pixel and sample from the camera's domains.
void GivesADirectionOfUnitLength(const CameraModel& model, std::int32_t column,
                                 std::int32_t row,
                                 const CameraSamples& samples) {
  const CameraRay ray = GenerateRay(model, {column, row}, samples);
  EXPECT_NEAR(base::math::Length(ray.direction.AsVector()), 1.0F,
              kUnitLengthUlps * std::numeric_limits<float>::epsilon());
}
FUZZ_TEST(GenerateRayTest, GivesADirectionOfUnitLength)
    .WithDomains(testing::CameraModels(), testing::PixelIndices(),
                 testing::PixelIndices(), testing::CameraSampleSets());

// How far from the near or the far plane the ray's clipping points may lie. The
// test carries them from the world back into camera space, in float. The error
// grows with the largest coordinate on the way. It grows too with the
// transform's condition number κ, the factor by which going through a transform
// and back can make a rounding error larger
// (tests/base/math/property_domains.h). So the bound counts ulps of that
// coordinate, times κ.
constexpr float kClippingUlps = 16.0F;

// Where a point of a ray lies along the camera's axis.
struct Axial {
  // The point's distance along the camera's −Z axis, in camera space.
  float distance = 0.0F;
  // The largest coordinate, in either space, that finding the distance
  // passes through. It is the scale of the rounding errors.
  float scale = 0.0F;
};

// Where the point of `ray` at `along` lies along the axis of the camera of
// `model`, at the ray's time.
Axial AxialOf(const CameraModel& model, const CameraRay& ray,
              base::math::RayParameter<float> along) {
  const base::math::Pointf<base::math::World> point =
      ray.origin + (along * ray.direction.AsVector());
  const base::math::Pointf<base::math::Camera> local = base::math::Inverse(
      camera_rays_internal::CameraToWorld(model, ray.time))(point);
  return {
      .distance = -local.z(),
      .scale = std::max({base::math::testing::LargestCoordinate(point),
                         base::math::testing::LargestCoordinate(ray.origin),
                         base::math::testing::LargestCoordinate(local)}),
  };
}

// The property: the ray of `model` through the pixel at `column` and `row`
// with `samples` crosses the near plane at t_min and the far plane at
// t_max. t_min comes before t_max. The fuzz test draws every camera model,
// pixel and sample from the camera's domains.
void ClipsAtTheNearAndFarPlanes(const CameraModel& model, std::int32_t column,
                                std::int32_t row,
                                const CameraSamples& samples) {
  const CameraRay ray = GenerateRay(model, {column, row}, samples);
  EXPECT_GT(ray.t_min, base::math::RayParameter<float>());
  EXPECT_LT(ray.t_min, ray.t_max);
  const float unit = kClippingUlps *
                     base::math::testing::ConditionNumber(
                         camera_rays_internal::CameraToWorld(model, ray.time)) *
                     std::numeric_limits<float>::epsilon();
  const Axial near = AxialOf(model, ray, ray.t_min);
  EXPECT_NEAR(near.distance, model.near.Value(), unit * near.scale);
  const Axial far = AxialOf(model, ray, ray.t_max);
  EXPECT_NEAR(far.distance, model.far.Value(), unit * far.scale);
}
FUZZ_TEST(GenerateRayTest, ClipsAtTheNearAndFarPlanes)
    .WithDomains(testing::CameraModels(), testing::PixelIndices(),
                 testing::PixelIndices(), testing::CameraSampleSets());

}  // namespace
}  // namespace umbra::render::backend::camera
