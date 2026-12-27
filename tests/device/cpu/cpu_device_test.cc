// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a CPU device (include/umbra/device/cpu/cpu_device.h). They check
// four properties:
//
// - When Embree fails to build a BVH, the error says whether memory ran out. A
//   device that runs out of memory sits out the rest of the run. Any other
//   failure stops the run.
// - A hit has a normal of unit length even before a trace fills it in, as every
//   normal has.
// - An image is the same whatever the size of the image tiles that it is cut
//   into. The image tiles need not divide the image, and the window of pixels
//   may start outside it. A pixel that no image tile held would have no sample.
//   A pixel that two image tiles held might be written by two threads at once.
// - The bytes that the device holds, split by kind, add up to all the bytes
//   that it holds. Each kind that the scene uses is counted under its own name.
// - The guiding field that the device holds for a frame counts with its films,
//   until the next commit drops it.
//
// tests/render/frontend/session/session_test.cc tests, through a whole render,
// the base color of what a ray meets.

#include "umbra/device/cpu/cpu_device.h"

#include <embree4/rtcore_device.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "training_samples.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/embree/errors.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::device::cpu {
namespace {

// A triangle that leans away from a camera 3 m in front of it. It covers
// part of the camera's view. So each pixel that meets it has a depth of its
// own, and the others have none. It owns what its change set views.
class LeaningTriangle {
 public:
  LeaningTriangle() {
    prototypes_.front().id = contract::prim::PrototypeId{0};
    prototypes_.front().path = "/World/triangle";
    prototypes_.front().points = samples_;
    prototypes_.front().triangles = triangles_;
    prototypes_.front().source_faces = source_faces_;
    prototypes_.front().face_vertex_counts = face_vertex_counts_;
    prototypes_.front().sidedness = contract::prim::Sidedness::kDoubleSided;
    prototypes_.front().instances = instances_;
    changes_.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(1);
    changes_.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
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
  [[nodiscard]] const contract::prim::ChangeSet& changes() const {
    return changes_;
  }

 private:
  std::array<contract::prim::Float3, 3> points_ = {
      contract::prim::Float3{.value = {-1.0F, -1.0F, 0.5F}, .padding = 0.0F},
      contract::prim::Float3{.value = {1.5F, -0.5F, 0.0F}, .padding = 0.0F},
      contract::prim::Float3{.value = {0.0F, 1.0F, -1.0F}, .padding = 0.0F},
  };
  std::array<std::span<const contract::prim::Float3>, 1> samples_ = {points_};
  std::array<contract::prim::Triangle, 1> triangles_ = {
      contract::prim::Triangle{0, 1, 2}};
  std::array<std::uint32_t, 1> source_faces_{};
  std::array<std::uint32_t, 1> face_vertex_counts_{3};
  std::array<base::math::Transformd<base::math::Object, base::math::World>, 1>
      to_world_{};
  std::array<contract::prim::Instance, 1> instances_ = {
      contract::prim::Instance{.to_world = to_world_, .primvars = {}}};
  std::array<contract::prim::Prototype, 1> prototypes_{};
  std::array<base::math::Transformd<base::math::Camera, base::math::World>, 1>
      camera_to_world_ = {base::math::Transformd<
          base::math::Camera, base::math::World>::Translation(0.0, 0.0, 3.0)};
  std::array<contract::prim::Camera, 1> cameras_ = {contract::prim::Camera{
      .id = contract::prim::CameraId{0},
      .path = "/World/camera",
      .projection = contract::prim::Projection::kPerspective,
      .camera_to_world = camera_to_world_,
      .focal_length = base::quantity::Meters<double>(0.035),
      .aperture = {base::quantity::Meters<double>(0.036),
                   base::quantity::Meters<double>(0.024)},
      .aperture_offset = {},
      .clipping_range = {base::quantity::Meters<double>(0.01),
                         base::quantity::Meters<double>(100.0)},
      .f_stop = 0.0,
      .focus_distance = base::quantity::Meters<double>(3.0),
      .exposure_scale = 1.0F,
  }};
  contract::prim::ChangeSet changes_;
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

// Returns the depth of the triangle, which `device` holds, rendered with
// camera 0. The data window is 67 × 45 pixels, and starts above and left of
// the image.
DepthFilm RenderDepthOn(CpuDevice& device) {
  const contract::product::PixelWindow window{.first = {-5, -3},
                                              .end = {62, 42}};
  const auto pixels = static_cast<std::size_t>(window.width()) *
                      static_cast<std::size_t>(window.height());
  DepthFilm film{.depth = std::vector<float>(pixels),
                 .counts = std::vector<float>(pixels)};
  const std::array vars = {
      contract::product::FilmVar{.source = contract::product::VarSource::kDepth,
                                 .pixels = film.depth,
                                 .channels = base::quantity::ChannelCount(1)}};
  const contract::product::FrameParameters frame{
      .shutter = {},
      .camera = contract::prim::CameraId{0},
      .image = {.resolution = {60, 40}, .window = window},
      .samples_per_pixel = base::quantity::SampleCount(kSamples),
      .vars = vars,
  };
  contract::pass::PassCounter passes(frame.samples_per_pixel);
  std::array<contract::film::HostFilm, 1> films;
  contract::pass::BatchLog unrecorded;
  const auto rendered = device.Render(frame, passes, films.front(), unrecorded);
  EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
  EXPECT_EQ(contract::film::TakeFilms(films,
                                      contract::film::PlanFilm(frame).value_or(
                                          contract::film::FilmLayout()),
                                      {.counts = film.counts, .vars = vars}),
            base::quantity::PassCount(kSamples));
  return film;
}

// Returns the depth of the triangle, rendered alone by a device with image
// tiles of `image_tile_size` pixels a side.
DepthFilm RenderDepth(std::int32_t image_tile_size) {
  const LeaningTriangle scene;
  CpuDevice device(base::identity::NumaNode{0},
                   {image_tile_size, image_tile_size});
  const auto committed = device.Commit(scene.changes());
  EXPECT_TRUE(committed.has_value()) << committed.error().message();
  return RenderDepthOn(device);
}

// Image tiles of any side render every pixel of the data window, with every
// sample. Four sides give one image, up to rounding: one image tile that holds
// the whole window, image tiles of 7 and of kImageTileSize, which do not divide
// it, and single pixels.
TEST(CpuDeviceRenderTest, IsTheSameImageWhateverTheImageTileSize) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  const DepthFilm whole = RenderDepth(128);
  // The triangle covers part of the window, so the depths tell pixels apart.
  EXPECT_THAT(whole.depth, testing::Contains(testing::Truly(
                               [](float depth) { return std::isinf(depth); })));
  EXPECT_THAT(whole.depth, testing::Contains(testing::Truly([](float depth) {
                return std::isfinite(depth);
              })));
  for (const std::int32_t image_tile_size :
       {1, 7, contract::product::kImageTileSize.x()}) {
    SCOPED_TRACE(image_tile_size);
    const DepthFilm rendered = RenderDepth(image_tile_size);
    EXPECT_THAT(rendered.counts,
                testing::Each(testing::Eq(static_cast<float>(kSamples))));
    EXPECT_THAT(rendered.depth,
                testing::Pointwise(testing::FloatNear(1e-5F), whole.depth));
  }
}

// A device's kinds sum to its held bytes, so no byte it holds goes
// unnamed. Once a product has rendered, the device holds a film and paths
// too. A commit of no change then counts them with the triangle's points,
// indices and BVHs.
TEST(CpuDeviceMemoryTest, CountsEveryByteHeldUnderAKind) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  const LeaningTriangle scene;
  CpuDevice device(base::identity::NumaNode{0});
  ASSERT_TRUE(device.Commit(scene.changes()).has_value());
  RenderDepthOn(device);
  contract::prim::ChangeSet unchanged;
  unchanged.ids = scene.changes().ids;
  ASSERT_TRUE(device.Commit(unchanged).has_value());

  const contract::metric::CommitFigures figures = device.last_commit();
  EXPECT_GT(figures.held_bytes, base::quantity::Bytes());
  EXPECT_EQ(figures.held_by_kind.total(), figures.held_bytes);
  using enum contract::metric::MemoryKind;
  for (const contract::metric::MemoryKind kind :
       {kPoints, kIndices, kStructures, kFilms, kPaths}) {
    EXPECT_GT(figures.held_by_kind.at(kind), base::quantity::Bytes())
        << contract::metric::kMemoryKindNames.at(std::to_underlying(kind));
  }
  EXPECT_EQ(figures.held_by_kind.at(kTextures), base::quantity::Bytes());
}

// The guiding field that the device holds for a frame counts under a kind of
// its own, in the commit's figures, as soon as the device takes it: the bytes
// of its arrays. The films hold what they held before. The next commit drops
// the field. The field is trained by Open PGL on 20,000 samples of a room with
// a window.
TEST(CpuDeviceMemoryTest,
     CountsTheGuidingFieldUnderItsOwnKindUntilTheNextCommit) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  auto field = base::bridge::openpgl::Field::Create(
      {base::math::Pointf<base::math::World>(0.0F, 0.0F, 0.0F),
       base::math::Pointf<base::math::World>(10.0F, 3.0F, 10.0F)});
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(
      field
          ->Train(render::backend::guiding::testing::RoomWithAWindow(20'000, 1))
          .has_value());
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();
  const auto arrays = render::backend::guiding::FieldArrays::Read(
      *bytes, base::bridge::openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const LeaningTriangle scene;
  CpuDevice device(base::identity::NumaNode{0});
  ASSERT_TRUE(device.Commit(scene.changes()).has_value());
  RenderDepthOn(device);
  contract::prim::ChangeSet unchanged;
  unchanged.ids = scene.changes().ids;
  ASSERT_TRUE(device.Commit(unchanged).has_value());
  using enum contract::metric::MemoryKind;
  const base::quantity::Bytes unguided =
      device.last_commit().held_by_kind.at(kFilms);

  ASSERT_TRUE(device.Guide(&*arrays).has_value());
  const contract::metric::CommitFigures guided = device.last_commit();
  ASSERT_TRUE(device.Commit(unchanged).has_value());

  const render::backend::guiding::GuidingField view = arrays->View();
  EXPECT_EQ(guided.held_by_kind.at(kGuiding),
            base::quantity::BytesOf<std::byte>(
                view.nodes.size_bytes() + view.regions.size_bytes() +
                view.neighbours.size_bytes() + view.lobes.size_bytes()));
  EXPECT_EQ(guided.held_by_kind.at(kFilms), unguided);
  EXPECT_EQ(guided.held_by_kind.total(), guided.held_bytes);
  EXPECT_EQ(device.last_commit().held_by_kind.at(kGuiding),
            base::quantity::Bytes());
}

// A build failure is worded by its cause. Embree out of memory is
// kResourceExhausted, which has the device sit out the rest of the run. Any
// other failure of a build is kUnavailable, which stops the render.
TEST(EmbreeBuildErrorTest, OutOfMemoryIsResourceExhausted) {
  EXPECT_EQ(base::bridge::embree::BuildError(RTC_ERROR_OUT_OF_MEMORY, "a light")
                .code(),
            base::core::ErrorCode::kResourceExhausted);
  EXPECT_EQ(
      base::bridge::embree::BuildError(RTC_ERROR_INVALID_OPERATION, "a light")
          .code(),
      base::core::ErrorCode::kUnavailable);
}

// Every normal has unit length, even a placeholder. A hit not filled in
// yet holds a placeholder normal, which nothing reads.
TEST(HitTest, HasANormalOfUnitLengthBeforeATrace) {
  EXPECT_FLOAT_EQ(base::math::Length(Hit{}.normal.AsVector()), 1.0F);
}

}  // namespace
}  // namespace umbra::device::cpu
