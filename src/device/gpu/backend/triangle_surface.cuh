// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a ray that leaves a triangle starts, on a GPU. A ray that leaves a
// surface starts a little off it, so that it does not meet the same surface
// again (include/umbra/base/math/reach.h). How far off depends on how the test
// of a ray against the surface rounds. A GPU tests a triangle in its ray
// tracing hardware, which rounds by the size of the triangle, along every
// axis. NVIDIA's OptiX Toolkit bounds that rounding, so its self-intersection
// avoidance finds the starts here
// (docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md).
//
// This is GPU code, which only nvcc compiles, into wavefront.cu. It runs in
// the triangles' closest-hit program.

#pragma once

#include <OptiXToolkit/ShaderUtil/OptixSelfIntersectionAvoidance.h>
#include <optix.h>

#include <array>

#include "optix_values.cuh"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/integrator/direct_light.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The point where the current ray meets the triangle of `vertices`, given in
// object space, and where the rays that leave the point start. `normal` is
// the triangle's normal in the world, facing the ray.
//
// NVIDIA's OptiX Toolkit finds them (SelfIntersectionAvoidance), in three
// steps:
// 1. It rebuilds the point from the hit's barycentric coordinates, and bounds
//    how far rounding may have moved it, and how far the hardware's test of a
//    ray against the triangle rounds. That test rounds by the size of the
//    triangle, along every axis (include/umbra/base/math/reach.h).
// 2. It carries the point, the normal and the bound to the world, through
//    the instance's transforms at the ray's time, and adds what they round.
// 3. It moves the point off the triangle by the bound, to each side, and
//    rounds each start away from the triangle.
//
// The vertices and the normal are passed by value: OptiX's unoptimized
// compile of a debug build loses a reference to a closest-hit program's
// temporary, as ReportHit's hit.
__device__ inline render::backend::integrator::SurfacePoint TriangleSurfaceAt(
    std::array<float3, 3> vertices,
    base::math::Normalf<base::math::World> normal) {
  float3 object_point{};
  float3 object_normal{};
  float object_offset = 0.0F;
  SelfIntersectionAvoidance::getSafeTriangleSpawnOffset(
      object_point, object_normal, object_offset, vertices[0], vertices[1],
      vertices[2], optixGetTriangleBarycentrics());
  float3 point{};
  float3 along{};
  float offset = 0.0F;
  SelfIntersectionAvoidance::transformSafeSpawnOffset(
      point, along, offset, object_point, object_normal, object_offset);
  float3 front{};
  float3 back{};
  SelfIntersectionAvoidance::offsetSpawnPoint(front, back, point, along,
                                              offset);
  // The toolkit's front lies on the side of the triangle's own normal. That
  // is `normal`, or its opposite when the ray meets the triangle's back.
  const bool facing =
      base::math::Dot(normal, ValueOf<base::math::Vectorf<base::math::World>>(
                                  along)) > 0.0F;
  return {
      .point = ValueOf<base::math::Pointf<base::math::World>>(point),
      .normal = normal,
      .front =
          ValueOf<base::math::Pointf<base::math::World>>(facing ? front : back),
      .back =
          ValueOf<base::math::Pointf<base::math::World>>(facing ? back : front),
  };
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
