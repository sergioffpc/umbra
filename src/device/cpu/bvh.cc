// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device builds its Embree BVHs at a commit: the BLAS of each
// prototype and of each shaped light, and the TLAS that instances them. See
// src/device/cpu/trace.h for the two levels and how a ray traces them. See
// include/umbra/device/memory/accel_update.h for build versus refit.
//
// Every scene is robust, so a ray cannot slip through a closed mesh. Two
// triangles that share an edge meet along a line of zero width. The last
// bits of a floating-point computation decide a ray that crosses the edge
// exactly. Embree's default trades those bits for speed. Rounding in its
// triangle test and its box tests can put the crossing point just outside
// both triangles. The ray then slips through the mesh as if through a
// crack. A robust scene gives up the optimizations that reduce arithmetic
// accuracy, and traverses its BVH robustly. So such rays hit the mesh. It
// costs some speed. It makes a diced mesh, whose faces share their edges
// exactly, closed to rays.
//
// How each is built:
//
// 1. A prototype: a scene with one triangle geometry.
//    a. The geometry shares the points in place, one vertex buffer per
//       motion sample (Embree's time steps).
//    b. The triangles are its index buffer.
//    c. A refittable geometry asks Embree for refit quality. Its scene is
//       dynamic and of low quality. Only at that setting does Embree honor
//       a geometry's own quality.
//    d. Committing the scene builds its BVH.
// 2. A refit: the same geometry is given the new points and committed
//    again. Embree recomputes the boxes of the tree it has.
// 3. A light: a scene with one user geometry of one primitive. Its bounds,
//    intersect and occluded functions call the single-source light shapes.
//    They act on the shape that the geometry's user data points to. They
//    convert Embree's ray into the shape's, and the shape's hit into
//    Embree's.
// 4. The TLAS: a scene with one instance geometry per placement.
//    a. Each instance has one transform per motion sample.
//    b. Each is attached under the id of its placement's index.
//    c. The placement also takes the size of the numbers that place the
//       instance, from the box of its BVH.
//
// After each commit, Embree's error on the thread says whether the commit
// failed.
//
// Sources:
// - Intel, "Embree API Reference", https://www.embree.org/api.html;
//   rtcSetSceneFlags, RTC_SCENE_FLAG_ROBUST.

#include "bvh.h"

#include <embree4/rtcore_buffer.h>
#include <embree4/rtcore_common.h>
#include <embree4/rtcore_device.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <array>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/bridge/embree/conversions.h"
#include "umbra/base/bridge/embree/errors.h"
#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/backend/light/light_shapes.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::base::bridge::embree::BuildError;
using ::umbra::base::bridge::embree::CheckBuild;
using ::umbra::base::bridge::embree::EmbreeBounds;
using ::umbra::base::bridge::embree::EmbreeMatrix;
using ::umbra::base::bridge::embree::Geometry;
using ::umbra::base::bridge::embree::Lanes;
using ::umbra::base::bridge::embree::SetHitParameter;
using ::umbra::base::bridge::embree::SetOccluded;
using ::umbra::base::core::Error;

// Gives the points of each motion sample of `prototype` to `geometry`. The
// geometry reads them in place: slot i is time step i. Float3's 16-byte
// stride is Embree's FLOAT3 format with padding, so no copy is made.
void SetPoints(RTCGeometry geometry,
               const contract::prim::Prototype& prototype) {
  unsigned int slot = 0;
  for (const std::span<const contract::prim::Float3> sample :
       prototype.points) {
    rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, slot,
                               RTC_FORMAT_FLOAT3, sample.data(), 0,
                               sizeof(contract::prim::Float3), sample.size());
    ++slot;
  }
}

// Attaches to `scene`, as its geometry 0, the triangles of `prototype`. The
// geometry has one time step per motion sample, and is built for `kind`. It
// attaches nothing when Embree cannot create the geometry. The scene's build
// then reports Embree's error.
void AttachTriangles(RTCDevice device, RTCScene scene,
                     const contract::prim::Prototype& prototype, BvhKind kind) {
  const Geometry owner(rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE));
  const RTCGeometry UMBRA_NULLABLE geometry = owner.get();
  if (geometry == nullptr) {
    return;
  }
  if (kind == BvhKind::kRefittable) {
    rtcSetGeometryBuildQuality(geometry, RTC_BUILD_QUALITY_REFIT);
  }
  // N time steps, equally spaced over the shutter. A ray's time
  // interpolates between them.
  rtcSetGeometryTimeStepCount(
      geometry, static_cast<unsigned int>(prototype.points.size()));
  SetPoints(geometry, prototype);
  rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0,
                             RTC_FORMAT_UINT3, prototype.triangles.data(), 0,
                             sizeof(contract::prim::Triangle),
                             prototype.triangles.size());
  rtcCommitGeometry(geometry);
  rtcAttachGeometryByID(scene, geometry, 0);
}

// Returns the shape a light geometry's user data points to. BuildLight sets
// it, and the shape outlives the geometry.
const render::backend::light::LightShape& ShapeOf(void* UMBRA_NULLABLE user)
    [[clang::nonblocking]] {
  return *static_cast<const render::backend::light::LightShape*>(user);
}

// The ray Embree passes a user geometry's callbacks, in the geometry's own
// space. Embree has carried the ray through the instance's inverse
// transform. Its direction may thus not be of unit length. Its
// [tnear, tfar] is the range of t still open, and tfar is the nearest hit so
// far.
[[nodiscard]] render::backend::light::ShapeRay ShapeRayOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return {
      .origin = {ray.org_x, ray.org_y, ray.org_z},
      .direction = {ray.dir_x, ray.dir_y, ray.dir_z},
      .t_min = base::math::RayParameter<float>(ray.tnear),
      .t_max = base::math::RayParameter<float>(ray.tfar),
  };
}

// The hit `shape_hit` on the user primitive that `args` intersects, for
// Embree to record. It holds the shape's normal, in light space, as the
// geometric normal. It holds the primitive, geometry and instance ids of
// `args`. The hit's t goes to the ray's tfar, which SetHitParameter sets.
[[nodiscard]] RTCHit HitOf(const render::backend::light::ShapeHit& shape_hit,
                           const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]] {
  RTCHit hit{};
  const base::math::Vectorf<base::math::Light> normal =
      shape_hit.normal.AsVector();
  hit.Ng_x = normal.x();
  hit.Ng_y = normal.y();
  hit.Ng_z = normal.z();
  hit.primID = args.primID;
  hit.geomID = args.geomID;
  // The instance the ray is in, from Embree's instancing stack. The stack is
  // one level deep in the CPU device's two-level BVH.
  hit.instID[0] = args.context->instID[0];
  return hit;
}

// Embree's bounds function of a light geometry. It gives the box of the one
// primitive, in light space, which Embree's BVH holds.
void LightBounds(const RTCBoundsFunctionArguments* const args) {
  *args->bounds_o = EmbreeBounds(
      render::backend::light::BoundsOf(ShapeOf(args->geometryUserPtr)));
}

// Embree's intersect function of a light geometry, on the hot path. Embree
// carries each valid ray of the packet into light space. The function
// intersects the ray with the shape analytically. A hit nearer than the
// ray's tfar shortens tfar, and becomes the ray's hit.
void LightIntersect(const RTCIntersectFunctionNArguments* const args)
    [[clang::nonblocking]] {
  const render::backend::light::LightShape& shape =
      ShapeOf(args->geometryUserPtr);
  RTCRayN* const rays = RTCRayHitN_RayN(args->rayhit, args->N);
  RTCHitN* const hits = RTCRayHitN_HitN(args->rayhit, args->N);
  unsigned int lane = 0;
  for (const int valid : Lanes(args->valid, args->N)) {
    const render::backend::light::ShapeHit hit =
        valid == 0
            ? render::backend::light::ShapeHit{}
            : render::backend::light::Intersect(
                  shape, ShapeRayOf(rtcGetRayFromRayN(rays, args->N, lane)));
    // Intersect only reports hits within the ray's [tnear, tfar]. So a hit
    // is always nearer than the nearest so far.
    if (render::backend::light::IsHit(hit)) {
      SetHitParameter(rays, args->N, lane, hit.parameter);
      const RTCHit out = HitOf(hit, *args);
      rtcCopyHitToHitN(hits, &out, args->N, lane);
    }
    ++lane;
  }
}

// Embree's occluded function of a light geometry, on the hot path. A
// shadow ray needs only whether something lies within its [tnear, tfar],
// not what is nearest.
void LightOccluded(const RTCOccludedFunctionNArguments* const args)
    [[clang::nonblocking]] {
  const render::backend::light::LightShape& shape =
      ShapeOf(args->geometryUserPtr);
  unsigned int lane = 0;
  for (const int valid : Lanes(args->valid, args->N)) {
    if (valid != 0 &&
        render::backend::light::IsHit(render::backend::light::Intersect(
            shape, ShapeRayOf(rtcGetRayFromRayN(args->ray, args->N, lane))))) {
      SetOccluded(args->ray, args->N, lane);
    }
    ++lane;
  }
}

// Attaches to `scene` a user geometry of one primitive, `shape`. It fails
// with Embree's error when Embree cannot create the geometry.
Status AttachLight(RTCDevice device, RTCScene scene,
                   render::backend::light::LightShape& shape) {
  const Geometry owner(rtcNewGeometry(device, RTC_GEOMETRY_TYPE_USER));
  const RTCGeometry UMBRA_NULLABLE geometry = owner.get();
  if (geometry == nullptr) {
    return std::unexpected(BuildError(device, "a light"));
  }
  rtcSetGeometryUserPrimitiveCount(geometry, 1);
  // The callbacks find the shape through the user data, not a copy. The
  // shape lives in the light's record, which stays put in its id table.
  rtcSetGeometryUserData(geometry, &shape);
  rtcSetGeometryBoundsFunction(geometry, LightBounds, nullptr);
  rtcSetGeometryIntersectFunction(geometry, LightIntersect);
  rtcSetGeometryOccludedFunction(geometry, LightOccluded);
  rtcCommitGeometry(geometry);
  rtcAttachGeometryByID(scene, geometry, 0);
  return {};
}

// Returns the box of `scene`, built, over the whole shutter. The box is in
// `Space`, the space of the scene's geometry. It is none for a scene without
// geometry, whose box is empty.
template <typename Space>
std::optional<base::math::Boxf<Space>> BoxOf(const Scene& scene) {
  RTCBounds bounds{};
  rtcGetSceneBounds(scene.get(), &bounds);
  if (!(bounds.lower_x <= bounds.upper_x)) {
    return std::nullopt;
  }
  return base::math::Boxf<Space>(
      {bounds.lower_x, bounds.lower_y, bounds.lower_z},
      {bounds.upper_x, bounds.upper_y, bounds.upper_z});
}

// Returns how large the numbers are that place the geometry of `scene` in
// the world, by the transforms `to_world`. It is the largest over the
// motion samples.
template <typename Space>
base::math::Reach ReachOf(
    const Scene& scene,
    std::span<const base::math::Transformd<Space, base::math::World>>
        to_world) {
  base::math::Reach reach;
  if (const auto box = BoxOf<Space>(scene); box.has_value()) {
    for (const base::math::Transformd<Space, base::math::World>& transform :
         to_world) {
      reach = Larger(reach, base::math::ReachOf(*box, transform));
    }
  }
  return reach;
}

// Makes a new robust scene on `device` (see this file's description). It is
// null when Embree cannot create one. The caller's build then reports
// Embree's error.
Scene NewRobustScene(RTCDevice device) {
  Scene scene(rtcNewScene(device));
  if (scene.get() != nullptr) {
    rtcSetSceneFlags(scene.get(), RTC_SCENE_FLAG_ROBUST);
  }
  return scene;
}

}  // namespace

std::expected<Scene, Error> BuildPrototype(
    RTCDevice device, const contract::prim::Prototype& prototype,
    BvhKind kind) {
  Scene scene = NewRobustScene(device);
  if (scene.get() == nullptr) {
    return std::unexpected(BuildError(device, prototype.path));
  }
  if (kind == BvhKind::kRefittable) {
    // Embree builds each geometry's BVH apart, with its own quality, only
    // in a dynamic scene at low quality. The dynamic flag joins the robust
    // flag.
    rtcSetSceneBuildQuality(scene.get(), RTC_BUILD_QUALITY_LOW);
    rtcSetSceneFlags(scene.get(),
                     rtcGetSceneFlags(scene.get()) | RTC_SCENE_FLAG_DYNAMIC);
  }
  if (!prototype.triangles.empty()) {
    AttachTriangles(device, scene.get(), prototype, kind);
  }
  rtcCommitScene(scene.get());
  if (auto checked = CheckBuild(device, prototype.path); !checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  return scene;
}

Status RefitPrototype(RTCDevice device, const Scene& scene,
                      const contract::prim::Prototype& prototype) {
  if (prototype.triangles.empty()) {
    return {};
  }
  // Geometry 0, as AttachTriangles attached it. The new points replace the
  // buffers. Committing the dynamic scene refits rather than rebuilds.
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const RTCGeometry geometry = rtcGetGeometry(scene.get(), 0);
  SetPoints(geometry, prototype);
  rtcCommitGeometry(geometry);
  rtcCommitScene(scene.get());
  return CheckBuild(device, prototype.path);
}

std::expected<Scene, Error> BuildLight(
    RTCDevice device, render::backend::light::LightShape& shape) {
  Scene scene = NewRobustScene(device);
  if (scene.get() == nullptr) {
    return std::unexpected(BuildError(device, "a light"));
  }
  if (auto attached = AttachLight(device, scene.get(), shape);
      !attached.has_value()) {
    return std::unexpected(std::move(attached.error()));
  }
  rtcCommitScene(scene.get());
  if (auto checked = CheckBuild(device, "a light"); !checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  return scene;
}

Tlas::Tlas(RTCDevice device)
    : device_(device), scene_(NewRobustScene(device)) {}

template <typename Space>
void Tlas::Add(const Scene& bvh,
               const contract::prim::Placement<Space>& instance,
               const Placement& placement) {
  if (scene_.get() == nullptr || bvh.get() == nullptr) {
    return;
  }
  const Geometry owner(rtcNewGeometry(device_, RTC_GEOMETRY_TYPE_INSTANCE));
  const RTCGeometry UMBRA_NULLABLE geometry = owner.get();
  if (geometry == nullptr) {
    return;
  }
  rtcSetGeometryInstancedScene(geometry, bvh.get());
  // One transform per motion sample of the instance. Embree interpolates
  // them linearly at a ray's time.
  rtcSetGeometryTimeStepCount(
      geometry, static_cast<unsigned int>(instance.to_world.size()));
  unsigned int step = 0;
  for (const base::math::Transformd<Space, base::math::World>& transform :
       instance.to_world) {
    // umbra's row-vector matrix, read row by row, is Embree's column-major
    // matrix for column vectors. The numbers are the same, and the meaning
    // is transposed.
    const std::array<float, 16> floats = EmbreeMatrix(transform);
    rtcSetGeometryTransform(geometry, step, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR,
                            floats.data());
    ++step;
  }
  rtcCommitGeometry(geometry);
  // The instance id a hit reports is the index of its placement.
  rtcAttachGeometryByID(scene_.get(), geometry,
                        static_cast<unsigned int>(placements_.size()));
  placements_.push_back(placement);
  placements_.back().reach = ReachOf<Space>(bvh, instance.to_world);
}

// The placements a TLAS holds: those of prototypes, and those of lights.
template void Tlas::Add(
    const Scene& bvh,
    const contract::prim::Placement<base::math::Object>& instance,
    const Placement& placement);
// See the placements of prototypes.
template void Tlas::Add(
    const Scene& bvh,
    const contract::prim::Placement<base::math::Light>& instance,
    const Placement& placement);

std::expected<std::pair<Scene, std::vector<Placement>>, Error>
Tlas::Build() && {
  if (scene_.get() != nullptr) {
    rtcCommitScene(scene_.get());
  }
  if (auto checked = CheckBuild(device_, "the TLAS"); !checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  return std::pair(std::move(scene_), std::move(placements_));
}

base::math::Boxf<base::math::World> WorldBoundsOf(RTCScene UMBRA_NULLABLE top) {
  if (top == nullptr) {
    return {};
  }
  // The bounds at the shutter's open and close. The instances move linearly
  // between them, so the two boxes hold every time between.
  RTCLinearBounds bounds{};
  rtcGetSceneLinearBounds(top, &bounds);
  base::math::Boxf<base::math::World> box =
      base::bridge::embree::WorldBox(bounds.bounds0);
  const base::math::Boxf<base::math::World> closed =
      base::bridge::embree::WorldBox(bounds.bounds1);
  if (closed.Min().x() <= closed.Max().x()) {
    box.ExtendBy(closed.Min());
    box.ExtendBy(closed.Max());
  }
  return box;
}

}  // namespace umbra::device::cpu::internal
