// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the synthetic scenes of benchmarks/fixtures/scenes.h are built.
//
// 1. A cloud makes one equilateral triangle of the cloud's edge, flat in the XY
//    plane, around the origin. Then, for each triangle of the cloud:
//    a. It draws a center uniformly in [-1, 1]³.
//    b. It draws three angles uniformly in [0, 2π), one for a turn around each
//       axis (Euler angles).
//    c. It turns the triangle by those angles, and moves it to the center.
//    No two triangles share a point, so a cloud of n triangles has 3n points.
// 2. An instanced cloud builds one cloud. It cuts the cube [-1, 1]³ into
//    k × k × k equal cells, with k = ⌈∛instances⌉, the least that gives each
//    instance a cell. Each instance is then placed in three steps:
//    a. It is scaled to its cell. The corners of the cloud's cube lie √3 from
//       its center, and a turn may bring a corner anywhere on the sphere of
//       that radius. That sphere has to fit a cell, which reaches 1/k from its
//       center. So the scale is s = (1/k) / √3. A triangle whose center lies
//       near a corner may still stick out a little.
//    b. It is turned by three random angles.
//    c. It is moved to the center of its cell.
//    umbra writes a point as a row, so the object-to-world transform reads from
//    left to right in that order: scale · rotation · translation
//    (include/umbra/base/math/transform.h).
// 3. The Scene constructor makes the prototype, and places it once per
//    transform. Each triangle is a source face of its own: a face of the mesh
//    as the scene file would hold it. The constructor then writes the change
//    set that adds the prototype, the light and the camera.

#include "fixtures/scenes.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

#include "umbra/base/math/random.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::fixtures {
namespace {

// The camera's distance from the origin along +Z.
constexpr base::quantity::Meters<double> kCameraDistance(3.0);
// A 35 mm lens over a 36 × 24 mm film. The view is about 54° wide.
constexpr base::quantity::Meters<double> kFocalLength(0.035);
constexpr base::quantity::Meters<double> kFilmWidth(0.036);
constexpr base::quantity::Meters<double> kFilmHeight(0.024);
// The light's distance from the origin along +Z, behind the camera.
constexpr base::quantity::Meters<double> kLightDistance(4.0);
// The side of the light, a square.
constexpr base::quantity::Meters<double> kLightSide(1.0);
// The half side of the plane. The camera sees 1.54 m on each side at 3 m.
// The plane reaches past that, so it fills the view.
constexpr base::quantity::Meters<float> kPlaneHalfSide(2.0F);

// A rotation by Euler angles drawn uniformly in [0, 2π) from `random`.
base::math::Transformd<base::math::Object, base::math::Object> RandomRotation(
    base::math::Random48& random) {
  const double turn = 2.0 * std::numbers::pi;
  // The angles are drawn in order, since an argument list's order of
  // evaluation is unspecified.
  const base::quantity::Radians<double> x_angle(random.Next(0.0, turn));
  const base::quantity::Radians<double> y_angle(random.Next(0.0, turn));
  const base::quantity::Radians<double> z_angle(random.Next(0.0, turn));
  return base::math::Transformd<base::math::Object,
                                base::math::Object>::EulerRotation(x_angle,
                                                                   y_angle,
                                                                   z_angle);
}

// The points and triangles of a cloud of `count` triangles (step 1).
std::pair<std::vector<contract::prim::Float3>,
          std::vector<contract::prim::Triangle>>
CloudMesh(std::uint32_t count, std::uint64_t seed) {
  base::math::Random48 random(seed);
  const double edge = 2.0 / std::cbrt(static_cast<double>(count));
  // The corners of an equilateral triangle of that edge around the origin,
  // counterclockwise seen from +Z. Each corner lies edge / √3 from the origin.
  const double radius = edge / std::sqrt(3.0);
  std::array<base::math::Vectord<base::math::Object>, 3> corners;
  for (std::size_t corner = 0; corner < corners.size(); ++corner) {
    const base::quantity::Radians<double> angle(
        2.0 * std::numbers::pi * static_cast<double>(corner) / 3.0);
    corners.at(corner) = base::math::Vectord<base::math::Object>(
        radius * base::math::Cos(angle), radius * base::math::Sin(angle), 0.0);
  }

  std::vector<contract::prim::Float3> points;
  std::vector<contract::prim::Triangle> triangles;
  points.reserve(std::size_t{count} * 3);
  triangles.reserve(count);
  for (std::uint32_t triangle = 0; triangle < count; ++triangle) {
    const double center_x = random.Next(-1.0, 1.0);
    const double center_y = random.Next(-1.0, 1.0);
    const double center_z = random.Next(-1.0, 1.0);
    const base::math::Pointd<base::math::Object> center(center_x, center_y,
                                                        center_z);
    const base::math::Transformd<base::math::Object, base::math::Object>
        rotation = RandomRotation(random);
    const auto first = static_cast<std::uint32_t>(points.size());
    for (const base::math::Vectord<base::math::Object>& corner : corners) {
      points.push_back(contract::prim::Float3{
          .value =
              base::math::Pointf<base::math::Object>(center + rotation(corner)),
          .padding = 0.0F,
      });
    }
    triangles.push_back(contract::prim::Triangle{first, first + 1, first + 2});
  }
  return {std::move(points), std::move(triangles)};
}

}  // namespace

Scene::Scene(
    std::vector<contract::prim::Float3> points,
    std::vector<contract::prim::Triangle> triangles,
    contract::prim::Sidedness sidedness,
    std::vector<base::math::Transformd<base::math::Object, base::math::World>>
        placements)
    : points_(std::move(points)),
      point_samples_{points_},
      triangles_(std::move(triangles)),
      source_faces_(triangles_.size()),
      face_vertex_counts_(triangles_.size(), 3) {
  for (std::size_t face = 0; face < source_faces_.size(); ++face) {
    source_faces_.at(face) = static_cast<std::uint32_t>(face);
  }
  placements_ = std::move(placements);
  instances_.reserve(placements_.size());
  for (const base::math::Transformd<base::math::Object, base::math::World>&
           placement : placements_) {
    instances_.push_back(contract::prim::Instance{
        .to_world = std::span(&placement, 1),
        .primvars = {},
    });
  }

  contract::prim::Prototype& prototype = prototypes_.at(0);
  prototype.id = contract::prim::PrototypeId{0};
  prototype.path = "/Bench/Mesh";
  prototype.points = point_samples_;
  prototype.triangles = triangles_;
  prototype.source_faces = source_faces_;
  prototype.face_vertex_counts = face_vertex_counts_;
  prototype.sidedness = sidedness;
  prototype.instances = instances_;

  light_to_world_.at(0) =
      base::math::Transformd<base::math::Light, base::math::World>::Translation(
          0.0, 0.0, kLightDistance.Value());
  light_instances_.at(0).to_world = light_to_world_;
  contract::prim::Light& light = lights_.at(0);
  light.id = contract::prim::LightId{0};
  light.path = "/Bench/Light";
  light.shape = contract::prim::Light::Rect{
      .width = kLightSide,
      .height = kLightSide,
      .texture = {},
  };
  light.instances = light_instances_;
  light.tilt_factors = light_tilt_factors_;

  camera_to_world_.at(0) =
      base::math::Transformd<base::math::Camera, base::math::World>::
          Translation(0.0, 0.0, kCameraDistance.Value());
  cameras_.at(0) = contract::prim::Camera{
      .id = contract::prim::CameraId{0},
      .path = "/Bench/Camera",
      .projection = contract::prim::Projection::kPerspective,
      .camera_to_world = camera_to_world_,
      .focal_length = kFocalLength,
      .aperture = {kFilmWidth, kFilmHeight},
      .aperture_offset = {},
      .clipping_range = {base::quantity::Meters<double>(0.01),
                         base::quantity::Meters<double>(100.0)},
      .f_stop = 0.0,
      .focus_distance = kCameraDistance,
      .exposure_scale = 1.0F,
  };

  changes_.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  changes_.ids.lights = contract::prim::IdCount<contract::prim::LightId>(1);
  changes_.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
  changes_.prototypes.added = prototypes_;
  changes_.lights.added = lights_;
  changes_.cameras.added = cameras_;
}

Scene Plane() {
  const float side = kPlaneHalfSide.Value();
  return Scene(
      {
          contract::prim::Float3{.value = {-side, -side, 0.0F},
                                 .padding = 0.0F},
          contract::prim::Float3{.value = {side, -side, 0.0F}, .padding = 0.0F},
          contract::prim::Float3{.value = {side, side, 0.0F}, .padding = 0.0F},
          contract::prim::Float3{.value = {-side, side, 0.0F}, .padding = 0.0F},
      },
      {contract::prim::Triangle{0, 1, 2}, contract::prim::Triangle{0, 2, 3}},
      contract::prim::Sidedness::kSingleSided,
      {base::math::Transformd<base::math::Object, base::math::World>()});
}

Scene Cloud(std::uint32_t triangles, std::uint64_t seed) {
  auto [points, mesh] = CloudMesh(triangles, seed);
  return Scene(
      std::move(points), std::move(mesh),
      contract::prim::Sidedness::kDoubleSided,
      {base::math::Transformd<base::math::Object, base::math::World>()});
}

Scene Instanced(std::uint32_t instances, std::uint32_t triangles_per_instance,
                std::uint64_t seed) {
  auto [points, mesh] = CloudMesh(triangles_per_instance, seed);
  // The placements draw from a sequence of their own. The prototype is
  // thus the same cloud as Cloud's for the same seed.
  base::math::Random48 random(seed + 1);
  const auto side = static_cast<std::uint32_t>(
      std::ceil(std::cbrt(static_cast<double>(instances))));
  const double cell = 2.0 / static_cast<double>(side);
  const double factor = cell / (2.0 * std::sqrt(3.0));
  const auto scale =
      base::math::Transformd<base::math::Object, base::math::Object>::Scaling(
          factor, factor, factor);

  std::vector<base::math::Transformd<base::math::Object, base::math::World>>
      placements;
  placements.reserve(instances);
  for (std::uint32_t instance = 0; instance < instances; ++instance) {
    const std::array<std::uint32_t, 3> index = {
        instance % side, (instance / side) % side, instance / (side * side)};
    const auto translation =
        base::math::Transformd<base::math::Object, base::math::World>::
            Translation(-1.0 + ((static_cast<double>(index[0]) + 0.5) * cell),
                        -1.0 + ((static_cast<double>(index[1]) + 0.5) * cell),
                        -1.0 + ((static_cast<double>(index[2]) + 0.5) * cell));
    placements.push_back(scale * RandomRotation(random) * translation);
  }
  return Scene(std::move(points), std::move(mesh),
               contract::prim::Sidedness::kDoubleSided, std::move(placements));
}

}  // namespace umbra::fixtures
