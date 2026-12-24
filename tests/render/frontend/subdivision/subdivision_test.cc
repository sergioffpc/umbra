// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the refinement of a subdivision surface across threads
// (include/umbra/render/frontend/subdivision/subdivision.h).
//
// The property. Threads tessellate the faces in parallel, and faces share the
// points along the cage's edges and at its vertices. The first face in the
// order of the faces makes a shared point, whichever thread is faster. So the
// refinement is the same on any number of threads. The test refines one cage on
// one thread and on several, and asks every array to be equal bit for bit.
//
// Why equal, and not close. An image is the same from run to run, except for
// the rounding of its means
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). A
// point that moves by the least step of a float moves the hits of the rays that
// graze the surface. No rounding of a mean accounts for that. For an index,
// close means nothing: a triangle that names another point is another triangle.
//
// What equal arrays show. The order of the faces alone decides these, and the
// threads never do:
// - which face makes a shared point;
// - on which face's surface the point is evaluated;
// - where every value is written.

#include "umbra/render/frontend/subdivision/subdivision.h"

#include <gtest/gtest.h>
#include <oneapi/tbb/task_arena.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::render::frontend::subdivision {
namespace {

// The cells of the cage's grid along each side.
constexpr std::uint32_t kCells = 8;
// The cage's points along each side.
constexpr std::uint32_t kSide = kCells + 1;

// The index of the cage's point at column `column`, row `row`.
std::uint32_t PointAt(std::uint32_t column, std::uint32_t row) {
  return (row * kSide) + column;
}

// See PointAt.
contract::prim::PointIndex PointIndexAt(std::uint32_t column,
                                        std::uint32_t row) {
  return contract::prim::PointIndex(PointAt(column, row));
}

// The arrays a Surface views, which outlive it. The spans of Cage,
// PointValues and FaceVaryingValues point into them.
struct CageArrays {
  // The point count of each face, 4 for a quad and 3 for a triangle.
  std::vector<std::uint32_t> counts;
  // The points of each face, counterclockwise seen from +y.
  std::vector<std::uint32_t> indices;
  // The faces that are holes, by index.
  std::vector<std::uint32_t> holes;
  // A semi-sharp edge and an infinitely sharp one, end to end.
  std::vector<Crease> creases;
  // An infinitely sharp point inside the grid.
  std::vector<Corner> corners;
  // The points at the frame, in meters, and at the second motion sample,
  // 1 cm along x.
  std::vector<contract::prim::Float3> frame;
  std::vector<contract::prim::Float3> later;
  // The two motion samples, viewing `frame` and `later`.
  std::vector<std::span<const contract::prim::Float3>> motion;
  // Three numbers per point, subdivided as the points are.
  std::vector<float> vertex_values;
  // One number per point, interpolated linearly.
  std::vector<float> varying_values;
  // The two primvars given per point, viewing the two arrays above.
  std::vector<PointValues> point_values;
  // Texture coordinates, two numbers per distinct value, one value per
  // point.
  std::vector<float> uvs;
  // The value of each face-vertex, which is its point's.
  std::vector<std::uint32_t> uv_indices;
  // The one face-varying channel, viewing `uvs` and `uv_indices`.
  std::vector<FaceVaryingValues> face_varying;
};

// A bumpy grid of 8 × 8 cells over 1 m. It has:
// - half its cells as quads, and half split into two triangles each, which
//   are irregular faces under Catmull-Clark;
// - a hole, a semi-sharp crease and a sharp corner inside;
// - an open boundary all around;
// - points that move within the shutter;
// - a vertex, a varying and a face-varying primvar.
void BuildCage(CageArrays& arrays) {
  for (std::uint32_t row = 0; row < kSide; ++row) {
    for (std::uint32_t column = 0; column < kSide; ++column) {
      // Across the grid and along it, from 0 to 1.
      const auto across = static_cast<float>(column) / kCells;
      const auto along = static_cast<float>(row) / kCells;
      // A bump makes the faces' sizes on screen differ, and so their
      // rates.
      const float height =
          0.1F * static_cast<float>(((column * 7) + (row * 3)) % 5);
      arrays.frame.push_back(
          {.value = {across, height, -along}, .padding = 0.0F});
      arrays.later.push_back(
          {.value = {across + 0.01F, height, -along}, .padding = 0.0F});
      arrays.vertex_values.insert(arrays.vertex_values.end(),
                                  {across, along, across * along});
      arrays.varying_values.push_back(across - along);
      arrays.uvs.insert(arrays.uvs.end(), {across, along});
    }
  }
  for (std::uint32_t row = 0; row < kCells; ++row) {
    for (std::uint32_t column = 0; column < kCells; ++column) {
      const std::array<std::uint32_t, 4> quad{
          PointAt(column, row),
          PointAt(column + 1, row),
          PointAt(column + 1, row + 1),
          PointAt(column, row + 1),
      };
      if ((column + row) % 2 == 0) {
        arrays.counts.push_back(4);
        arrays.indices.insert(arrays.indices.end(), quad.begin(), quad.end());
      } else {
        arrays.counts.insert(arrays.counts.end(), {3, 3});
        arrays.indices.insert(arrays.indices.end(), {
                                                        quad.at(0),
                                                        quad.at(1),
                                                        quad.at(2),
                                                        quad.at(0),
                                                        quad.at(2),
                                                        quad.at(3),
                                                    });
      }
    }
  }
  // The texture coordinates are the points' own, shared at every vertex.
  arrays.uv_indices = arrays.indices;
  arrays.holes.push_back(5);
  arrays.creases.push_back({.from = PointIndexAt(3, 3),
                            .to = PointIndexAt(3, 4),
                            .sharpness = 2.5F});
  arrays.creases.push_back({.from = PointIndexAt(3, 4),
                            .to = PointIndexAt(3, 5),
                            .sharpness = 10.0F});
  arrays.corners.push_back({.point = PointIndexAt(6, 6), .sharpness = 10.0F});
  arrays.motion = {arrays.frame, arrays.later};
  arrays.point_values = {
      {
          .values = arrays.vertex_values,
          .components = contract::prim::ComponentCount(3),
          .smoothness = Smoothness::kSmooth,
      },
      {
          .values = arrays.varying_values,
          .components = contract::prim::ComponentCount(1),
          .smoothness = Smoothness::kLinear,
      },
  };
  arrays.face_varying = {
      {
          .values = arrays.uvs,
          .components = contract::prim::ComponentCount(2),
          .indices = arrays.uv_indices,
      },
  };
}

// The surface of `arrays`, diced at 2 pixels for a perspective camera. The
// camera is 1 m in front of the grid's near edge and 1 m above it. The
// result is thousands of triangles, finer near the camera.
Surface SurfaceOf(const CageArrays& arrays) {
  return {
      .cage =
          {
              .face_vertex_counts = arrays.counts,
              .face_vertex_indices = arrays.indices,
              .holes = arrays.holes,
              .creases = arrays.creases,
              .corners = arrays.corners,
              .points = arrays.frame,
              .point_motion = arrays.motion,
          },
      .point_values = arrays.point_values,
      .face_varying = arrays.face_varying,
      .dicing =
          {
              .scale =
                  {
                      .projection = contract::prim::Projection::kPerspective,
                      .pixels_per_unit = Pixels<double>(200.0),
                      .near = base::quantity::Meters<double>(0.1),
                  },
              .viewpoint =
                  {
                      .object_to_world = {},
                      .eye =
                          base::math::Pointd<base::math::World>(0.5, 1.0, 1.0),
                  },
              .rate = Pixels<double>(2.0),
          },
  };
}

// The bits of each of `values`. They compare equal only when the floats are
// the same float. −0 and +0 differ, and a NaN equals itself.
std::vector<std::uint32_t> Bits(std::span<const float> values) {
  std::vector<std::uint32_t> bits;
  bits.reserve(values.size());
  for (const float value : values) {
    bits.push_back(std::bit_cast<std::uint32_t>(value));
  }
  return bits;
}

// The bits of the coordinates of `points`, three per point.
std::vector<std::uint32_t> Bits(
    std::span<const contract::prim::Float3> points) {
  std::vector<float> values;
  values.reserve(points.size() * 3);
  for (const contract::prim::Float3& point : points) {
    values.insert(values.end(),
                  {point.value.x(), point.value.y(), point.value.z()});
  }
  return Bits(values);
}

// `surface` refined on at most `threads` threads.
std::expected<Refinement, std::string> RefineOn(int threads,
                                                const Surface& surface) {
  tbb::task_arena arena(threads);
  return arena.execute([&] { return Refine(surface); });
}

// A refinement is the same bit for bit on any number of threads. The bumpy
// grid refines on one thread and on several, and every array matches.
TEST(RefineTest, IsTheSameBitForBitOnAnyNumberOfThreads) {
  CageArrays arrays;
  BuildCage(arrays);
  const Surface surface = SurfaceOf(arrays);
  const auto serial = RefineOn(1, surface);
  ASSERT_TRUE(serial.has_value()) << serial.error();
  // Enough faces that each thread gets many. A mesh that shares no point
  // between threads would show nothing.
  ASSERT_GT(serial->triangles.size(), 10'000U) << serial->triangles.size();
  for (const int threads : {2, 7, 16}) {
    const auto parallel = RefineOn(threads, surface);
    ASSERT_TRUE(parallel.has_value()) << parallel.error();
    ASSERT_EQ(parallel->points.size(), serial->points.size());
    for (std::size_t sample = 0; sample < serial->points.size(); ++sample) {
      EXPECT_EQ(Bits(parallel->points.at(sample)),
                Bits(serial->points.at(sample)))
          << threads << " threads, motion sample " << sample;
    }
    EXPECT_EQ(parallel->triangles, serial->triangles) << threads;
    EXPECT_EQ(parallel->source_faces, serial->source_faces) << threads;
    EXPECT_EQ(parallel->corners, serial->corners) << threads;
    EXPECT_EQ(Bits(parallel->normals), Bits(serial->normals)) << threads;
    ASSERT_EQ(parallel->point_values.size(), serial->point_values.size());
    for (std::size_t index = 0; index < serial->point_values.size(); ++index) {
      EXPECT_EQ(Bits(parallel->point_values.at(index)),
                Bits(serial->point_values.at(index)))
          << threads << " threads, point values " << index;
    }
    ASSERT_EQ(parallel->face_varying.size(), serial->face_varying.size());
    for (std::size_t channel = 0; channel < serial->face_varying.size();
         ++channel) {
      EXPECT_EQ(Bits(parallel->face_varying.at(channel)),
                Bits(serial->face_varying.at(channel)))
          << threads << " threads, face-varying channel " << channel;
    }
    EXPECT_EQ(std::bit_cast<std::uint64_t>(parallel->longest_edge.Value()),
              std::bit_cast<std::uint64_t>(serial->longest_edge.Value()))
        << threads;
  }
}

}  // namespace
}  // namespace umbra::render::frontend::subdivision
