// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The synthetic scenes that the benchmarks commit and render. Each scene is
// a change set (include/umbra/contract/prim/change_set.h), with the arrays its
// views point into. The change set adds one prototype, one light and one
// camera to a device that holds nothing. Each scene stands for a kind of
// real scene:
// - The plane: two triangles that fill the view. It measures a render's
//   fixed costs, with almost no geometry to build or trace through.
// - The cloud: triangles scattered through a cube, at random orientations.
//   Each triangle is about the size of the gaps between them. It stands for
//   a dense mesh, such as foliage or a scanned model. Its BVH is deep. A
//   ray passes through several triangles' bounds before it hits one.
// - The instanced cloud: one cloud placed many times on a grid. Each
//   instance is turned and scaled at random. It stands for a scene of
//   instanced assets, such as a forest or a crowd. Its TLAS holds the
//   instances.
//
// The camera stands at 3 m on +Z and looks down -Z at the origin. It has a
// 35 mm lens and a 36 × 24 mm film. It sees about 3 m across at the plane
// z = 0. The cloud lies within [-1, 1] m on every axis and fills most of
// the view. A rect light of 1 m² hangs 1 m behind the camera. The light
// shines past the camera onto the scene, so every hit samples a light and
// casts a shadow ray. Nothing has a material, so every triangle shows the
// fallback material (include/umbra/render/backend/material/base_color.h).
//
// The randomness comes from a seeded base::math::Random48. The same seed gives
// the same scene on every machine and build, so two runs time the same
// work.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fixtures {

// The seed of a scene when the case names none.
inline constexpr std::uint64_t kDefaultSeed = 1;

// A synthetic scene. It owns everything that its change set's views point
// into. A Scene cannot be copied or moved, since its change set points into
// its own members. The functions below return it by guaranteed copy
// elision. `const fixtures::Scene scene = fixtures::Cloud(100'000);` thus
// builds the scene in place.
class Scene {
 public:
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;
  Scene(Scene&&) = delete;
  Scene& operator=(Scene&&) = delete;
  ~Scene() = default;

  // The change set that adds the scene to a device that holds nothing. It
  // adds prototype 0 with its instances, light 0 and camera 0, and no
  // material or texture. It is valid while the scene lives. A device reads
  // it only during its commit.
  [[nodiscard]] const contract::prim::ChangeSet& changes() const {
    return changes_;
  }

  // The prototype's points, in meters in its object space. A case copies
  // this array to move the points and commit them again as a kPoints
  // update.
  [[nodiscard]] std::span<const contract::prim::Float3> points() const {
    return points_;
  }

  // The triangles of the prototype, counted once. A device builds its BLAS
  // over them.
  [[nodiscard]] std::uint64_t prototype_triangles() const {
    return triangles_.size();
  }

  // The triangles that rays can meet: the prototype's, once per instance.
  // A throughput in triangles per second divides this figure.
  [[nodiscard]] std::uint64_t triangles() const {
    return triangles_.size() * placements_.size();
  }

 private:
  friend Scene Plane();
  friend Scene Cloud(std::uint32_t triangles, std::uint64_t seed);
  friend Scene Instanced(std::uint32_t instances,
                         std::uint32_t triangles_per_instance,
                         std::uint64_t seed);

  // The scene of a mesh of `points` and `triangles`, with the light and the
  // camera. `sidedness` says which sides of the triangles are seen. Each of
  // `placements`, an object-to-world transform, places the mesh once.
  Scene(
      std::vector<contract::prim::Float3> points,
      std::vector<contract::prim::Triangle> triangles,
      contract::prim::Sidedness sidedness,
      std::vector<base::math::Transformd<base::math::Object, base::math::World>>
          placements);

  // The prototype's points, one motion sample.
  std::vector<contract::prim::Float3> points_;
  // The one motion sample of the points: a view of points_.
  std::array<std::span<const contract::prim::Float3>, 1> point_samples_;
  // The triangles, as indices into points_.
  std::vector<contract::prim::Triangle> triangles_;
  // The source face of each triangle: i for triangle i. Each triangle is a
  // source face of its own.
  std::vector<std::uint32_t> source_faces_;
  // The vertex count of every source face: 3.
  std::vector<std::uint32_t> face_vertex_counts_;
  // The transform of each instance, one motion sample.
  std::vector<base::math::Transformd<base::math::Object, base::math::World>>
      placements_;
  // The instances, one per placement. Each views its transform.
  std::vector<contract::prim::Instance> instances_;
  // The scene's one prototype, prototype 0.
  std::array<contract::prim::Prototype, 1> prototypes_;
  // The light's one transform.
  std::array<base::math::Transformd<base::math::Light, base::math::World>, 1>
      light_to_world_;
  // The light's one instance, a view of its transform.
  std::array<contract::prim::LightInstance, 1> light_instances_;
  // The tilt factor of the light's instance.
  std::array<float, 1> light_tilt_factors_{1.0F};
  // The scene's one light, light 0.
  std::array<contract::prim::Light, 1> lights_;
  // The camera's one transform.
  std::array<base::math::Transformd<base::math::Camera, base::math::World>, 1>
      camera_to_world_;
  // The scene's one camera, camera 0.
  std::array<contract::prim::Camera, 1> cameras_;
  // The change set, which views the members above.
  contract::prim::ChangeSet changes_;
};

// A 4 × 4 m square of two triangles at z = 0, facing the camera. It fills
// the view.
[[nodiscard]] Scene Plane();

// A cloud of `triangles` triangles scattered through the cube [-1, 1]³ m,
// seen from both sides. Each triangle has a random orientation. Its edge is
// about the mean gap between triangles, 2 / ∛triangles m. The cloud is thus
// as opaque at every size.
[[nodiscard]] Scene Cloud(std::uint32_t triangles,
                          std::uint64_t seed = kDefaultSeed);

// A cloud of `triangles_per_instance` triangles, placed `instances` times.
// Each instance takes one cell of a cubic grid over [-1, 1]³ m. Each
// instance is turned at random and scaled to its cell.
[[nodiscard]] Scene Instanced(std::uint32_t instances,
                              std::uint32_t triangles_per_instance,
                              std::uint64_t seed = kDefaultSeed);

}  // namespace umbra::fixtures

UMBRA_ASSUME_NONNULL_END
