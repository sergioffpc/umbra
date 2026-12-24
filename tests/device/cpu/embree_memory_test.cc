// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that a CPU device that is gone is charged nothing more for Embree's
// memory (src/device/cpu/embree_memory.h).
//
// Each device has an account of the bytes that Embree allocates for it. A
// thread that enters the device's arena notes the account, and drops the note
// as it leaves. But oneTBB tells nobody that a thread leaves once the device is
// gone. So a thread that is still in the arena at that moment keeps its note.
// Its next allocation through Embree must not write to the account, whose
// memory is freed.
//
// What fails. AddressSanitizer catches a write into freed memory. Without it,
// the write corrupts the heap, and the process aborts later. Threads stay in an
// arena longest on a loaded machine, and there the test catches the write on
// every run. On an idle machine, they often leave in time.

#include <embree4/rtcore.h>
#include <gtest/gtest.h>
#include <oneapi/tbb/parallel_for.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/cpu/cpu_device.h"

namespace umbra::device::cpu {
namespace {

// The side, in quads, of a grid large enough for Embree to build its BVH
// on many of the arena's threads.
constexpr std::uint32_t kSide = 400;

// A grid of kSide × kSide quads, two triangles each, at z = -1.
struct Grid {
  Grid() {
    for (std::uint32_t y = 0; y <= kSide; ++y) {
      for (std::uint32_t x = 0; x <= kSide; ++x) {
        points.push_back(
            {.value = {static_cast<float>(x), static_cast<float>(y), -1.0F},
             .padding = 0.0F});
      }
    }
    for (std::uint32_t y = 0; y < kSide; ++y) {
      for (std::uint32_t x = 0; x < kSide; ++x) {
        const std::uint32_t corner = (y * (kSide + 1)) + x;
        triangles.push_back({corner, corner + 1, corner + kSide + 1});
        triangles.push_back(
            {corner + 1, corner + kSide + 2, corner + kSide + 1});
      }
    }
    for (std::uint32_t face = 0; face < triangles.size(); ++face) {
      source_faces.push_back(face);
      face_vertex_counts.push_back(3);
    }
    samples = {std::span<const contract::prim::Float3>(points)};
    prototype.path = "/Grid";
    prototype.points = samples;
    prototype.triangles = triangles;
    prototype.source_faces = source_faces;
    prototype.face_vertex_counts = face_vertex_counts;
    prototype.instances = instances;
  }

  // What the prototype views: the grid's corners, row by row, its
  // triangles, each its own face, and its one sample of points.
  std::vector<contract::prim::Float3> points;
  std::vector<contract::prim::Triangle> triangles;
  std::vector<std::uint32_t> source_faces;
  std::vector<std::uint32_t> face_vertex_counts;
  std::array<std::span<const contract::prim::Float3>, 1> samples;
  // The grid's one instance, where the grid lies.
  std::array<base::math::Transformd<base::math::Object, base::math::World>, 1>
      identity{};
  std::array<contract::prim::Instance, 1> instances = {
      contract::prim::Instance{.to_world = identity, .primvars = {}}};
  // The grid as prototype 0.
  contract::prim::Prototype prototype;
};

// No Embree allocation is charged to a gone device's account. Each round
// makes a device, commits a grid that the arena's pool threads build, and
// destroys the device. Then the pool threads allocate through Embree.
TEST(EmbreeMemoryTest, AGoneDevicesAccountIsChargedNoMore) {
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  const RTCDevice UMBRA_NULLABLE embree = base::bridge::embree::ProcessDevice();
  ASSERT_NE(embree, nullptr);
  const Grid grid;
  const std::array prototypes = {grid.prototype};
  for (int round = 0; round < 20; ++round) {
    {
      CpuDevice device(base::identity::NumaNode{0});
      contract::prim::ChangeSet changes;
      changes.ids.prototypes =
          contract::prim::IdCount<contract::prim::PrototypeId>(1);
      changes.prototypes.added = prototypes;
      ASSERT_TRUE(device.Commit(changes).has_value());
    }
    // Embree allocations on the pool threads, out of any device's arena.
    // Each task commits and releases a scene of one geometry.
    tbb::parallel_for(0, 64, [embree](int /*task*/) {
      const RTCScene scene = rtcNewScene(embree);
      const RTCGeometry geometry =
          rtcNewGeometry(embree, RTC_GEOMETRY_TYPE_TRIANGLE);
      rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0,
                              RTC_FORMAT_FLOAT3, 3 * sizeof(float), 3);
      rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0,
                              RTC_FORMAT_UINT3, 3 * sizeof(unsigned), 1);
      rtcCommitGeometry(geometry);
      rtcAttachGeometry(scene, geometry);
      rtcReleaseGeometry(geometry);
      rtcCommitScene(scene);
      rtcReleaseScene(scene);
    });
  }
}

}  // namespace
}  // namespace umbra::device::cpu
