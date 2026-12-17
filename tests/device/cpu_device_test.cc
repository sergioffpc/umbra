// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a CPU device (include/umbra/device/cpu/cpu_device.h). They
// check three properties:
//
// - How the device words Embree's failure to build a BVH. Out of memory has
//   the device sit out the rest of the run. Any other failure stops it.
// - A hit's normal has unit length before a trace fills it in, as every
//   normal has.
// - A product is the same image whatever the side of the tiles its batches
//   are cut into. This holds when the tiles do not divide the data window,
//   and when the window starts outside the image. A pixel that no tile held
//   would keep no sample. A pixel that two tiles held could be written by
//   two threads at once.
//
// tests/delegate/session_test.cc tests, through a render, the base color a
// render gives what a ray meets.

#include "umbra/device/cpu/cpu_device.h"

#include <embree4/rtcore_device.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/quantity.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/embree/errors.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::device::cpu {
namespace {

// A triangle that leans away from a camera 3 m in front of it. It covers
// part of the camera's view. So each pixel that meets it has a depth of its
// own, and the others have none. It owns what its change set views.
class LeaningTriangle {
 public:
  LeaningTriangle() {
    prototypes_.front().id = PrototypeId{0};
    prototypes_.front().path = "/World/triangle";
    prototypes_.front().points = samples_;
    prototypes_.front().triangles = triangles_;
    prototypes_.front().source_faces = source_faces_;
    prototypes_.front().face_vertex_counts = face_vertex_counts_;
    prototypes_.front().sidedness = Sidedness::kDoubleSided;
    prototypes_.front().instances = instances_;
    changes_.ids = {.prototypes = 1, .cameras = 1};
    changes_.prototypes.added = prototypes_;
    changes_.cameras.added = cameras_;
  }
  LeaningTriangle(const LeaningTriangle&) = delete;
  LeaningTriangle& operator=(const LeaningTriangle&) = delete;
  LeaningTriangle(LeaningTriangle&&) = delete;
  LeaningTriangle& operator=(LeaningTriangle&&) = delete;
  ~LeaningTriangle() = default;

  // The change set that adds the triangle and its camera, camera 0, to a
  // device that holds nothing.
  [[nodiscard]] const ChangeSet& changes() const { return changes_; }

 private:
  std::array<Float3, 3> points_ = {
      Float3{.value = {-1.0F, -1.0F, 0.5F}, .padding = 0.0F},
      Float3{.value = {1.5F, -0.5F, 0.0F}, .padding = 0.0F},
      Float3{.value = {0.0F, 1.0F, -1.0F}, .padding = 0.0F},
  };
  std::array<std::span<const Float3>, 1> samples_ = {points_};
  std::array<Triangle, 1> triangles_ = {Triangle{0, 1, 2}};
  std::array<std::uint32_t, 1> source_faces_{};
  std::array<std::uint32_t, 1> face_vertex_counts_{3};
  std::array<math::Transformd<math::Object, math::World>, 1> to_world_{};
  std::array<Instance, 1> instances_ = {
      Instance{.to_world = to_world_, .primvars = {}}};
  std::array<Prototype, 1> prototypes_{};
  std::array<math::Transformd<math::Camera, math::World>, 1> camera_to_world_ =
      {math::Transformd<math::Camera, math::World>::Translation(0.0, 0.0, 3.0)};
  std::array<Camera, 1> cameras_ = {Camera{
      .id = CameraId{0},
      .path = "/World/camera",
      .projection = Projection::kPerspective,
      .camera_to_world = camera_to_world_,
      .focal_length = core::Meters<double>(0.035),
      .aperture = {core::Meters<double>(0.036), core::Meters<double>(0.024)},
      .aperture_offset = {},
      .clipping_range = {core::Meters<double>(0.01),
                         core::Meters<double>(100.0)},
      .f_stop = 0.0,
      .focus_distance = core::Meters<double>(3.0),
      .exposure_scale = 1.0F,
  }};
  ChangeSet changes_;
};

// The depth of each pixel of a product, in meters, and its samples.
struct DepthFilm {
  // The mean depth of each pixel, in meters. It is +∞ where the triangle
  // is not.
  std::vector<float> depth;
  // The samples each pixel took.
  std::vector<float> counts;
};

// The samples per pixel of the product RenderDepth renders.
constexpr std::uint32_t kSamples = 10;

// Returns the depth of the triangle, rendered alone by a device with tiles
// of `tile_size` pixels a side. The data window is 67 × 45 pixels, and
// starts above and left of the image.
DepthFilm RenderDepth(std::int32_t tile_size) {
  const PixelWindow window{.x_min = -5, .y_min = -3, .x_end = 62, .y_end = 42};
  const auto pixels = static_cast<std::size_t>(window.width()) *
                      static_cast<std::size_t>(window.height());
  DepthFilm film{.depth = std::vector<float>(pixels),
                 .counts = std::vector<float>(pixels)};
  const LeaningTriangle scene;
  CpuDevice device(0, tile_size);
  const auto committed = device.Commit(scene.changes());
  EXPECT_TRUE(committed.has_value()) << committed.error().message();

  const std::array vars = {FilmVar{
      .source = VarSource::kDepth, .pixels = film.depth, .channels = 1}};
  const FrameParameters frame{
      .shutter = {},
      .camera = CameraId{0},
      .image = {.resolution = {60, 40}, .window = window},
      .samples_per_pixel = kSamples,
      .vars = vars,
  };
  PassCounter passes(frame.samples_per_pixel);
  std::array<HostFilm, 1> films;
  BatchLog unrecorded;
  const auto rendered = device.Render(frame, passes, films.front(), unrecorded);
  EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
  EXPECT_EQ(TakeFilms(films, PlanFilm(frame).value_or(FilmLayout()),
                      {.counts = film.counts, .vars = vars}),
            kSamples);
  return film;
}

// Tiles of any side render every pixel of the data window, with every
// sample. Four sides give one image, up to rounding: one tile that holds the
// whole window, tiles of 7 and of kTileSize, which do not divide it, and
// single pixels.
TEST(CpuDeviceRenderTest, IsTheSameImageWhateverTheTileSize) {
  const auto embree = ext::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  const DepthFilm whole = RenderDepth(128);
  // The triangle covers part of the window, so the depths tell pixels apart.
  EXPECT_THAT(whole.depth, testing::Contains(testing::Truly(
                               [](float depth) { return std::isinf(depth); })));
  EXPECT_THAT(whole.depth, testing::Contains(testing::Truly([](float depth) {
                return std::isfinite(depth);
              })));
  for (const std::int32_t tile_size : {1, 7, kTileSize}) {
    SCOPED_TRACE(tile_size);
    const DepthFilm tiled = RenderDepth(tile_size);
    EXPECT_THAT(tiled.counts,
                testing::Each(testing::Eq(static_cast<float>(kSamples))));
    EXPECT_THAT(tiled.depth,
                testing::Pointwise(testing::FloatNear(1e-5F), whole.depth));
  }
}

// A build failure is worded by its cause. Embree out of memory is
// kResourceExhausted, which has the device sit out the rest of the run. Any
// other failure of a build is kUnavailable, which stops the render.
TEST(EmbreeBuildErrorTest, OutOfMemoryIsResourceExhausted) {
  EXPECT_EQ(ext::embree::BuildError(RTC_ERROR_OUT_OF_MEMORY, "a light").code(),
            core::ErrorCode::kResourceExhausted);
  EXPECT_EQ(
      ext::embree::BuildError(RTC_ERROR_INVALID_OPERATION, "a light").code(),
      core::ErrorCode::kUnavailable);
}

// Every normal has unit length, even a placeholder. A hit not filled in
// yet holds a placeholder normal, which nothing reads.
TEST(HitTest, HasANormalOfUnitLengthBeforeATrace) {
  EXPECT_FLOAT_EQ(math::Length(Hit{}.normal.AsVector()), 1.0F);
}

}  // namespace
}  // namespace umbra::device::cpu
