// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The synthetic scenes that the benchmarks commit and render. A commit brings a
// scene to a device, which then renders it.
//
// The problem. A scene from a film would show what a render really costs. But
// such scenes are large, few may be shared, and each mixes many costs in one
// number. The solution is three small made-up scenes. Each stands for one kind
// of real scene, and keeps one cost apart:
//
// - The plane: two triangles that fill the view. There is almost nothing to
//   build, and almost nothing to search. So it shows what a render costs
//   whatever the scene.
// - The cloud: many triangles scattered through a cube, each turned at random.
//   It stands for dense geometry, such as foliage or a scanned model. A device
//   finds what a ray hits by going down a tree of boxes, a BVH
//   (include/umbra/device/memory/accel_update.h). Here the tree is deep, and
//   the ray enters the boxes of several triangles before it hits one.
// - The instanced cloud: one small cloud, placed many times on a grid, each
//   placement turned at random. It stands for copies of one object, such as the
//   trees of a forest or the people of a crowd. The device holds the triangles
//   once, and a second tree, the TLAS, over the placements.
//
// The view. Every scene has the same camera and the same light. Seen from the
// side, with distances in meters along z:
//
//   z      -1     0     1           3     4
//           ┌───────────┐
//           │   cloud   │  ◀─────── ◉     ▌
//           └───────────┘        camera  light
//
// The camera has a 35 mm lens and a 36 × 24 mm film. At z = 0, it sees about 3
// m across. The plane lies there, and is 4 m wide. The centers of the cloud's
// triangles lie within [-1, 1] m on every axis, so the cloud fills most of the
// view.
//
// The light is a square of 1 m², 1 m behind the camera, and shines the same way
// as the camera looks. The camera is no object, so it blocks nothing. A surface
// that a ray hits, and that faces the light, costs one more ray: the shadow
// ray, which finds out whether something blocks the light
// (include/umbra/render/backend/integrator/direct_light.h). So a benchmark
// counts that cost too. No triangle has a material. Each shows the fallback
// material, a gray (include/umbra/render/backend/material/base_color.h).
//
// The same work every time. The random places and turns come from a seeded
// base::math::Random48. The same seed gives the same scene on every machine and
// in every build (include/umbra/base/math/random.h). So two runs time the same
// work.
//
// A scene reaches a device as a change set, the list of what is new
// (include/umbra/contract/prim/change_set.h). Here it adds one prototype, one
// light and one camera to a device that holds nothing. A prototype is a mesh
// that the device holds once, and an instance is one placement of it
// (include/umbra/render/frontend/delegate/instancer.h).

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

// A synthetic scene. It owns everything that its change set points into. That
// includes its own members, so a Scene cannot be copied or moved. The functions
// below return it by guaranteed copy elision, which builds it in place: `const
// fixtures::Scene scene = fixtures::Cloud(100'000);`.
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

  // The triangles of the prototype, counted once. A device builds one tree of
  // boxes over them, the prototype's BLAS.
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
  // camera. `sidedness` is the prototype's: whether the mesh says that it is
  // seen from both sides. Each of `placements`, an object-to-world transform,
  // places the mesh once.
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

// A cloud of `triangles` triangles, each turned at random, with their centers
// scattered through the cube [-1, 1]³ m. The mesh is double-sided.
//
// The edge of a triangle is 2 / ∛`triangles` m, about the distance from one
// triangle to the next. A cloud of more triangles thus has smaller ones, closer
// together. At every size, a ray along the view goes about six edge lengths
// into the cloud before it hits a triangle. A million triangles have edges of 2
// cm.
[[nodiscard]] Scene Cloud(std::uint32_t triangles,
                          std::uint64_t seed = kDefaultSeed);

// A cloud of `triangles_per_instance` triangles, placed `instances` times. A
// cubic grid cuts the cube [-1, 1]³ m into cells. Each instance has a cell of
// its own. It is turned at random, and scaled to fit the cell. All have the
// same scale.
[[nodiscard]] Scene Instanced(std::uint32_t instances,
                              std::uint32_t triangles_per_instance,
                              std::uint64_t seed = kDefaultSeed);

}  // namespace umbra::fixtures

UMBRA_ASSUME_NONNULL_END
