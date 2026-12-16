// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The synthetic scenes the benchmarks commit and render: each a change set
// that adds one prototype, one light and one camera to a device that holds
// nothing (see include/umbra/device/change_set.h), with the arrays its views
// point into. Each stands for a kind of real scene:
//
// - the plane, two triangles that fill the view: a render's fixed costs,
//   with almost no geometry to build or trace through;
// - the cloud, triangles scattered through a cube, of random orientation
//   and about the size of the gaps between them: a dense mesh of many
//   triangles, as foliage or a scanned model, whose BVH is deep and whose
//   rays pass through several triangles' bounds before they hit one;
// - the instanced cloud, one cloud placed many times on a grid, each
//   instance turned and scaled at random: a scene of instanced assets, as a
//   forest or a crowd, whose TLAS holds the instances.
//
// The camera stands at 3 m on +Z and looks down -Z at the origin, with a
// 35 mm lens and a 36 × 24 mm film: it sees about 3 m across at the plane,
// z = 0, and the cloud, within [-1, 1] m on every axis, fills most of the
// view. A rect light of 1 m² hangs 1 m behind the camera and shines past it on
// the scene, so that every hit samples a light and casts a shadow ray. Nothing
// has a material, so every triangle shows the fallback
// material (see include/umbra/material/base_color.h).
//
// The randomness comes from math::Random48, seeded: the same seed gives the
// same scene on every machine and build, so that two runs time the same
// work.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fixtures {

// The seed of a scene when the case names none.
inline constexpr std::uint64_t kDefaultSeed = 1;

// A synthetic scene, owning everything its change set's views point into.
// It cannot be copied or moved, since its change set points into its own
// members; the functions below return it by guaranteed copy elision, so
// `const fixtures::Scene scene = fixtures::Cloud(100'000);` builds it in place.
class Scene {
 public:
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;
  Scene(Scene&&) = delete;
  Scene& operator=(Scene&&) = delete;
  ~Scene() = default;

  // What adds the scene to a device that holds nothing: prototype 0 with
  // its instances, light 0 and camera 0, and no material or texture. Valid
  // while the scene lives; a device reads it only during its commit.
  [[nodiscard]] const device::ChangeSet& changes() const { return changes_; }

  // The prototype's points, in meters in its object space: the array a case
  // copies to move them and commit them again as a kPoints update.
  [[nodiscard]] std::span<const device::Float3> points() const {
    return points_;
  }

  // The triangles of the prototype, held once: what a device builds its
  // BLAS over.
  [[nodiscard]] std::uint64_t prototype_triangles() const {
    return triangles_.size();
  }

  // The triangles rays can meet: the prototype's, once per instance. The
  // figure a throughput in triangles per second divides.
  [[nodiscard]] std::uint64_t triangles() const {
    return triangles_.size() * placements_.size();
  }

 private:
  friend Scene Plane();
  friend Scene Cloud(std::uint32_t triangles, std::uint64_t seed);
  friend Scene Instanced(std::uint32_t instances,
                         std::uint32_t triangles_per_instance,
                         std::uint64_t seed);

  // The scene of a mesh of `points` and `triangles`, whose triangles are
  // seen from `sidedness`, placed once by each of `placements`, the
  // object-to-world transforms, with the camera.
  Scene(std::vector<device::Float3> points,
        std::vector<device::Triangle> triangles, device::Sidedness sidedness,
        std::vector<math::Transformd<math::Object, math::World>> placements);

  // The prototype's points, one motion sample.
  std::vector<device::Float3> points_;
  // The one motion sample of the points: a view of points_.
  std::array<std::span<const device::Float3>, 1> point_samples_;
  // Indices into points_.
  std::vector<device::Triangle> triangles_;
  // Each triangle its own source face, a triangle: i for triangle i.
  std::vector<std::uint32_t> source_faces_;
  // 3 for every source face.
  std::vector<std::uint32_t> face_vertex_counts_;
  // The transform of each instance, one motion sample.
  std::vector<math::Transformd<math::Object, math::World>> placements_;
  // One per placement, each a view of its transform.
  std::vector<device::Instance> instances_;
  // The scene's one prototype, prototype 0.
  std::array<device::Prototype, 1> prototypes_;
  // The light's one transform.
  std::array<math::Transformd<math::Light, math::World>, 1> light_to_world_;
  // The light's one instance, a view of its transform.
  std::array<device::LightInstance, 1> light_instances_;
  // The tilt factor of that instance.
  std::array<float, 1> light_tilt_factors_{1.0F};
  // The scene's one light, light 0.
  std::array<device::Light, 1> lights_;
  // The camera's one transform.
  std::array<math::Transformd<math::Camera, math::World>, 1> camera_to_world_;
  // The scene's one camera, camera 0.
  std::array<device::Camera, 1> cameras_;
  // Views of the members above.
  device::ChangeSet changes_;
};

// A 4 × 4 m square at z = 0, facing the camera, of two triangles; it fills
// the view.
[[nodiscard]] Scene Plane();

// `triangles` triangles scattered through the cube [-1, 1]³ m, each of
// random orientation with an edge about the mean gap between them,
// 2 / ∛triangles m, so that the cloud is as opaque at every size; seen from
// both sides.
[[nodiscard]] Scene Cloud(std::uint32_t triangles,
                          std::uint64_t seed = kDefaultSeed);

// A cloud of `triangles_per_instance` triangles placed `instances` times,
// one instance per cell of a cubic grid over [-1, 1]³ m, each turned at
// random and scaled to its cell.
[[nodiscard]] Scene Instanced(std::uint32_t instances,
                              std::uint32_t triangles_per_instance,
                              std::uint64_t seed = kDefaultSeed);

}  // namespace umbra::fixtures

UMBRA_ASSUME_NONNULL_END
