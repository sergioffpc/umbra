// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the synthetic scenes of benchmarks/fixtures/scenes.h are built.
//
// 1. A cloud builds each triangle in three steps:
//    a. It draws a center uniformly in [-1, 1]³.
//    b. It draws three Euler angles uniformly in [0, 2π).
//    c. It turns an equilateral triangle of the cloud's edge by those
//       angles, and moves it to the center. The triangle is made in the XY
//       plane around the origin.
//    Each triangle's three points are its own: the mesh shares no point
//    between triangles.
// 2. An instanced cloud builds one cloud. It lays the instances on a cubic
//    grid over [-1, 1]³, of k = ⌈∛instances⌉ cells per side. Each instance
//    is placed in three steps:
//    a. It is scaled by s = (2 / k) / (2·√3). The cloud reaches about √3
//       from its center, so the scaled cloud, turned any way, stays within
//       its cell.
//    b. It is turned by random Euler angles.
//    c. It is moved to its cell's center.
//    With row vectors, the object-to-world transform reads in that order:
//    scale · rotation · translation (include/umbra/math/transform.h).
// 3. The Scene constructor gives each triangle its own source face. It
//    places the prototype once per transform. It writes the change set that
//    adds the prototype, the light and the camera.

#include "fixtures/scenes.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

#include "umbra/core/quantity.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/math/random.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"

namespace umbra::fixtures {
namespace {

// The camera's distance from the origin along +Z.
constexpr core::Meters<double> kCameraDistance(3.0);
// A 35 mm lens over a 36 × 24 mm film: about 54° across.
constexpr core::Meters<double> kFocalLength(0.035);
constexpr core::Meters<double> kFilmWidth(0.036);
constexpr core::Meters<double> kFilmHeight(0.024);
// The light's distance from the origin along +Z, behind the camera.
constexpr core::Meters<double> kLightDistance(4.0);
// The side of the light, a square.
constexpr core::Meters<double> kLightSide(1.0);
// The half side of the plane. The camera sees 1.54 m on each side at 3 m.
// The plane reaches past that, so it fills the view.
constexpr core::Meters<float> kPlaneHalfSide(2.0F);

// A rotation by Euler angles drawn uniformly in [0, 2π) from `random`.
math::Transformd<math::Object, math::Object> RandomRotation(
    math::Random48& random) {
  const double turn = 2.0 * std::numbers::pi;
  // The angles are drawn in order, since an argument list's order of
  // evaluation is unspecified.
  const core::Radians<double> x_angle(random.Next(0.0, turn));
  const core::Radians<double> y_angle(random.Next(0.0, turn));
  const core::Radians<double> z_angle(random.Next(0.0, turn));
  return math::Transformd<math::Object, math::Object>::EulerRotation(
      x_angle, y_angle, z_angle);
}

// The points and triangles of a cloud of `count` triangles (step 1).
std::pair<std::vector<device::Float3>, std::vector<device::Triangle>> CloudMesh(
    std::uint32_t count, std::uint64_t seed) {
  math::Random48 random(seed);
  const double edge = 2.0 / std::cbrt(static_cast<double>(count));
  // The corners of an equilateral triangle of that edge around the origin,
  // counterclockwise seen from +Z. Its circumradius is edge / √3.
  const double radius = edge / std::sqrt(3.0);
  std::array<math::Vectord<math::Object>, 3> corners;
  for (std::size_t corner = 0; corner < corners.size(); ++corner) {
    const core::Radians<double> angle(2.0 * std::numbers::pi *
                                      static_cast<double>(corner) / 3.0);
    corners.at(corner) = math::Vectord<math::Object>(
        radius * math::Cos(angle), radius * math::Sin(angle), 0.0);
  }

  std::vector<device::Float3> points;
  std::vector<device::Triangle> triangles;
  points.reserve(std::size_t{count} * 3);
  triangles.reserve(count);
  for (std::uint32_t triangle = 0; triangle < count; ++triangle) {
    const double center_x = random.Next(-1.0, 1.0);
    const double center_y = random.Next(-1.0, 1.0);
    const double center_z = random.Next(-1.0, 1.0);
    const math::Pointd<math::Object> center(center_x, center_y, center_z);
    const math::Transformd<math::Object, math::Object> rotation =
        RandomRotation(random);
    const auto first = static_cast<std::uint32_t>(points.size());
    for (const math::Vectord<math::Object>& corner : corners) {
      points.push_back(device::Float3{
          .value = math::Pointf<math::Object>(center + rotation(corner)),
          .padding = 0.0F,
      });
    }
    triangles.push_back(device::Triangle{first, first + 1, first + 2});
  }
  return {std::move(points), std::move(triangles)};
}

}  // namespace

Scene::Scene(
    std::vector<device::Float3> points, std::vector<device::Triangle> triangles,
    device::Sidedness sidedness,
    std::vector<math::Transformd<math::Object, math::World>> placements)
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
  for (const math::Transformd<math::Object, math::World>& placement :
       placements_) {
    instances_.push_back(device::Instance{
        .to_world = std::span(&placement, 1),
        .primvars = {},
    });
  }

  device::Prototype& prototype = prototypes_.at(0);
  prototype.id = device::PrototypeId{0};
  prototype.path = "/Bench/Mesh";
  prototype.points = point_samples_;
  prototype.triangles = triangles_;
  prototype.source_faces = source_faces_;
  prototype.face_vertex_counts = face_vertex_counts_;
  prototype.sidedness = sidedness;
  prototype.instances = instances_;

  light_to_world_.at(0) =
      math::Transformd<math::Light, math::World>::Translation(
          0.0, 0.0, kLightDistance.Value());
  light_instances_.at(0).to_world = light_to_world_;
  device::Light& light = lights_.at(0);
  light.id = device::LightId{0};
  light.path = "/Bench/Light";
  light.shape = device::Light::Rect{
      .width = kLightSide,
      .height = kLightSide,
      .texture = {},
  };
  light.instances = light_instances_;
  light.tilt_factors = light_tilt_factors_;

  camera_to_world_.at(0) =
      math::Transformd<math::Camera, math::World>::Translation(
          0.0, 0.0, kCameraDistance.Value());
  cameras_.at(0) = device::Camera{
      .id = device::CameraId{0},
      .path = "/Bench/Camera",
      .projection = device::Projection::kPerspective,
      .camera_to_world = camera_to_world_,
      .focal_length = kFocalLength,
      .aperture = {kFilmWidth, kFilmHeight},
      .aperture_offset = {},
      .clipping_range = {core::Meters<double>(0.01),
                         core::Meters<double>(100.0)},
      .f_stop = 0.0,
      .focus_distance = kCameraDistance,
      .exposure_scale = 1.0F,
  };

  changes_.ids = {.prototypes = 1, .lights = 1, .cameras = 1};
  changes_.prototypes.added = prototypes_;
  changes_.lights.added = lights_;
  changes_.cameras.added = cameras_;
}

Scene Plane() {
  const float side = kPlaneHalfSide.Value();
  return Scene(
      {
          device::Float3{.value = {-side, -side, 0.0F}, .padding = 0.0F},
          device::Float3{.value = {side, -side, 0.0F}, .padding = 0.0F},
          device::Float3{.value = {side, side, 0.0F}, .padding = 0.0F},
          device::Float3{.value = {-side, side, 0.0F}, .padding = 0.0F},
      },
      {device::Triangle{0, 1, 2}, device::Triangle{0, 2, 3}},
      device::Sidedness::kSingleSided,
      {math::Transformd<math::Object, math::World>()});
}

Scene Cloud(std::uint32_t triangles, std::uint64_t seed) {
  auto [points, mesh] = CloudMesh(triangles, seed);
  return Scene(std::move(points), std::move(mesh),
               device::Sidedness::kDoubleSided,
               {math::Transformd<math::Object, math::World>()});
}

Scene Instanced(std::uint32_t instances, std::uint32_t triangles_per_instance,
                std::uint64_t seed) {
  auto [points, mesh] = CloudMesh(triangles_per_instance, seed);
  // The placements draw from a sequence of their own. The prototype is
  // thus the same cloud as Cloud's for the same seed.
  math::Random48 random(seed + 1);
  const auto side = static_cast<std::uint32_t>(
      std::ceil(std::cbrt(static_cast<double>(instances))));
  const double cell = 2.0 / static_cast<double>(side);
  const double factor = cell / (2.0 * std::sqrt(3.0));
  const auto scale = math::Transformd<math::Object, math::Object>::Scaling(
      factor, factor, factor);

  std::vector<math::Transformd<math::Object, math::World>> placements;
  placements.reserve(instances);
  for (std::uint32_t instance = 0; instance < instances; ++instance) {
    const std::array<std::uint32_t, 3> index = {
        instance % side, (instance / side) % side, instance / (side * side)};
    const auto translation =
        math::Transformd<math::Object, math::World>::Translation(
            -1.0 + ((static_cast<double>(index[0]) + 0.5) * cell),
            -1.0 + ((static_cast<double>(index[1]) + 0.5) * cell),
            -1.0 + ((static_cast<double>(index[2]) + 0.5) * cell));
    placements.push_back(scale * RandomRotation(random) * translation);
  }
  return Scene(std::move(points), std::move(mesh),
               device::Sidedness::kDoubleSided, std::move(placements));
}

}  // namespace umbra::fixtures
