// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device builds its Embree BVHs at a commit: the bottom level of
// each prototype and of each shaped light, and the top level that instances
// them. See src/device/cpu/trace.h for the two levels and how a ray traces
// them, and include/umbra/device/accel_update.h for build versus refit.
//
// Every scene is robust. Two triangles that share an edge meet along a line
// of zero width, so a ray that crosses the edge exactly is decided by the
// last bits of a floating-point computation. Embree's default trades those
// bits for speed: rounding in its triangle test and in its box tests can
// put the crossing point just outside both triangles, and the ray slips
// through a closed mesh as if through a crack. A robust scene gives up the
// optimisations that reduce arithmetic accuracy and traverses its BVH
// robustly, so such rays hit the mesh. It costs some speed, and makes a
// diced mesh, whose faces share their edges exactly, closed to rays.
//
// How each is built:
//
// 1. A prototype: a scene with one triangle geometry, its points shared in
//    place, one vertex buffer per motion sample (Embree's time steps), and
//    its triangles as the index buffer. A refittable one asks Embree for
//    refit quality on the geometry, with a low-quality, dynamic scene, the
//    only setting at which Embree honours a geometry's own quality.
//    Committing the scene builds its BVH.
// 2. A refit: the same geometry is given the new points and committed
//    again; Embree recomputes the boxes of the tree it has.
// 3. A light: a scene with one user geometry of one primitive, whose bounds,
//    intersect and occluded functions call the single-source light shapes,
//    on the shape the geometry's user data points to.
// 4. The top level: a scene with one instance geometry per placement, each
//    with one transform per motion sample of the instance, attached under
//    the id of its placement's index.
//
// After each commit, Embree's error on the thread says whether it failed.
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
#include <span>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/light_shapes.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/conversions.h"
#include "umbra/ext/embree/errors.h"
#include "umbra/ext/embree/owners.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::ext::embree::BuildError;
using ::umbra::ext::embree::CheckBuild;
using ::umbra::ext::embree::EmbreeBounds;
using ::umbra::ext::embree::EmbreeMatrix;
using ::umbra::ext::embree::Geometry;
using ::umbra::ext::embree::HitOf;
using ::umbra::ext::embree::Lanes;
using ::umbra::ext::embree::ShapeRayOf;

// Gives the points of each motion sample of `prototype` to `geometry`, which
// reads them in place: slot i is time step i. Float3's 16-byte stride is
// Embree's FLOAT3 format with padding, so no copy is made.
void SetPoints(RTCGeometry geometry, const device::Prototype& prototype) {
  unsigned int slot = 0;
  for (const std::span<const device::Float3> sample : prototype.points) {
    rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, slot,
                               RTC_FORMAT_FLOAT3, sample.data(), 0,
                               sizeof(device::Float3), sample.size());
    ++slot;
  }
}

// Attaches to `scene`, as its geometry 0, the triangles of `prototype`, with
// one time step per motion sample, built for `kind`. Attaches nothing when
// Embree cannot create the geometry, whose error the scene's build then
// reports.
void AttachTriangles(RTCDevice device, RTCScene scene,
                     const device::Prototype& prototype, BvhKind kind) {
  const Geometry owner(rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE));
  const RTCGeometry UMBRA_NULLABLE geometry = owner.get();
  if (geometry == nullptr) {
    return;
  }
  if (kind == BvhKind::kRefittable) {
    rtcSetGeometryBuildQuality(geometry, RTC_BUILD_QUALITY_REFIT);
  }
  // N time steps, equally spaced over the shutter, that a ray's time
  // interpolates between.
  rtcSetGeometryTimeStepCount(
      geometry, static_cast<unsigned int>(prototype.points.size()));
  SetPoints(geometry, prototype);
  rtcSetSharedGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0,
                             RTC_FORMAT_UINT3, prototype.triangles.data(), 0,
                             sizeof(device::Triangle),
                             prototype.triangles.size());
  rtcCommitGeometry(geometry);
  rtcAttachGeometryByID(scene, geometry, 0);
}

// The shape a light geometry's user data points to: BuildLight sets it,
// and the shape outlives the geometry.
const device::LightShape& ShapeOf(void* UMBRA_NULLABLE user)
    [[clang::nonblocking]] {
  return *static_cast<const device::LightShape*>(user);
}

// Embree's bounds function of a light geometry: the box of its one
// primitive, in the light's own space, which Embree's BVH holds.
void LightBounds(const RTCBoundsFunctionArguments* const args) {
  *args->bounds_o =
      EmbreeBounds(device::BoundsOf(ShapeOf(args->geometryUserPtr)));
}

// Embree's intersect function of a light geometry, on the hot path: for
// each valid ray of the packet, carried into the light's own space by
// Embree, the analytic intersection with the shape; a hit nearer than the
// ray's tfar shortens tfar and becomes the ray's hit.
void LightIntersect(const RTCIntersectFunctionNArguments* const args)
    [[clang::nonblocking]] {
  const device::LightShape& shape = ShapeOf(args->geometryUserPtr);
  RTCRayN* const rays = RTCRayHitN_RayN(args->rayhit, args->N);
  RTCHitN* const hits = RTCRayHitN_HitN(args->rayhit, args->N);
  unsigned int lane = 0;
  for (const int valid : Lanes(args->valid, args->N)) {
    const device::ShapeHit hit =
        valid == 0
            ? device::ShapeHit{}
            : device::Intersect(
                  shape, ShapeRayOf(rtcGetRayFromRayN(rays, args->N, lane)));
    // Intersect only reports hits within the ray's [tnear, tfar], so a hit
    // is always nearer than the nearest so far.
    if (device::IsHit(hit)) {
      RTCRayN_tfar(rays, args->N, lane) = hit.distance;
      const RTCHit out = HitOf(hit, *args);
      rtcCopyHitToHitN(hits, &out, args->N, lane);
    }
    ++lane;
  }
}

// Embree's occluded function of a light geometry, on the hot path: a
// shadow ray needs only whether something lies within its [tnear, tfar],
// not what is nearest, and Embree's convention for "occluded" is a tfar of
// −∞.
void LightOccluded(const RTCOccludedFunctionNArguments* const args)
    [[clang::nonblocking]] {
  const device::LightShape& shape = ShapeOf(args->geometryUserPtr);
  unsigned int lane = 0;
  for (const int valid : Lanes(args->valid, args->N)) {
    if (valid != 0 &&
        device::IsHit(device::Intersect(
            shape, ShapeRayOf(rtcGetRayFromRayN(args->ray, args->N, lane))))) {
      RTCRayN_tfar(args->ray, args->N, lane) = -__builtin_huge_valf();
    }
    ++lane;
  }
}

// Attaches to `scene` a user geometry of one primitive, `shape`. Fails with
// kUnavailable, with Embree's error, when Embree cannot create it.
Status AttachLight(RTCDevice device, RTCScene scene,
                   device::LightShape& shape) {
  const Geometry owner(rtcNewGeometry(device, RTC_GEOMETRY_TYPE_USER));
  const RTCGeometry UMBRA_NULLABLE geometry = owner.get();
  if (geometry == nullptr) {
    return std::unexpected(BuildError(device, "a light"));
  }
  rtcSetGeometryUserPrimitiveCount(geometry, 1);
  // The callbacks find the shape through the user data, not a copy: it
  // lives in the light's record, which stays put in its id table.
  rtcSetGeometryUserData(geometry, &shape);
  rtcSetGeometryBoundsFunction(geometry, LightBounds, nullptr);
  rtcSetGeometryIntersectFunction(geometry, LightIntersect);
  rtcSetGeometryOccludedFunction(geometry, LightOccluded);
  rtcCommitGeometry(geometry);
  rtcAttachGeometryByID(scene, geometry, 0);
  return {};
}

// A new scene on `device`, robust (see this file's description); null when
// Embree cannot create one, whose error the caller's build then reports.
Scene NewRobustScene(RTCDevice device) {
  Scene scene(rtcNewScene(device));
  if (scene.get() != nullptr) {
    rtcSetSceneFlags(scene.get(), RTC_SCENE_FLAG_ROBUST);
  }
  return scene;
}

}  // namespace

std::expected<Scene, Error> BuildPrototype(RTCDevice device,
                                           const device::Prototype& prototype,
                                           BvhKind kind) {
  Scene scene = NewRobustScene(device);
  if (scene.get() == nullptr) {
    return std::unexpected(BuildError(device, prototype.path));
  }
  if (kind == BvhKind::kRefittable) {
    // Embree builds each geometry's BVH apart, with its own quality, only
    // in a dynamic scene at low quality. Dynamic joins the robust flag.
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
                      const device::Prototype& prototype) {
  if (prototype.triangles.empty()) {
    return {};
  }
  // Geometry 0, as AttachTriangles attached it. The new points replace the
  // buffers; committing the dynamic scene refits rather than rebuilds.
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const RTCGeometry geometry = rtcGetGeometry(scene.get(), 0);
  SetPoints(geometry, prototype);
  rtcCommitGeometry(geometry);
  rtcCommitScene(scene.get());
  return CheckBuild(device, prototype.path);
}

std::expected<Scene, Error> BuildLight(RTCDevice device,
                                       device::LightShape& shape) {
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

TopLevel::TopLevel(RTCDevice device)
    : device_(device), scene_(NewRobustScene(device)) {}

template <typename Space>
void TopLevel::Add(const Scene& bvh, const device::Placement<Space>& instance,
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
  // One transform per motion sample of the instance, which Embree
  // interpolates linearly at a ray's time.
  rtcSetGeometryTimeStepCount(
      geometry, static_cast<unsigned int>(instance.to_world.size()));
  unsigned int step = 0;
  for (const math::Transformd<Space, math::World>& transform :
       instance.to_world) {
    // umbra's row-vector matrix, row by row, is Embree's column-major
    // matrix for column vectors: the same numbers, transposed meaning.
    const std::array<float, 16> floats = EmbreeMatrix(transform.ToImath());
    rtcSetGeometryTransform(geometry, step, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR,
                            floats.data());
    ++step;
  }
  rtcCommitGeometry(geometry);
  // The instance id a hit reports is the index of its placement.
  rtcAttachGeometryByID(scene_.get(), geometry,
                        static_cast<unsigned int>(placements_.size()));
  placements_.push_back(placement);
}

// The placements a top level holds: of prototypes and of lights.
template void TopLevel::Add(const Scene& bvh,
                            const device::Placement<math::Object>& instance,
                            const Placement& placement);
// See the placements of prototypes.
template void TopLevel::Add(const Scene& bvh,
                            const device::Placement<math::Light>& instance,
                            const Placement& placement);

std::expected<std::pair<Scene, std::vector<Placement>>, Error>
TopLevel::Build() && {
  if (scene_.get() != nullptr) {
    rtcCommitScene(scene_.get());
  }
  if (auto checked = CheckBuild(device_, "the top level");
      !checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  return std::pair(std::move(scene_), std::move(placements_));
}

}  // namespace umbra::device::cpu::internal
