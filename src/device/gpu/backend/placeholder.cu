// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator's OptiX programs, compiled by nvcc to PTX and
// by the driver's OptiX when a device first renders. The integrator is a
// placeholder: it shades no light, and writes for each pixel a color made
// from the camera ray's direction and the first hit's depth and normal, as
// the CPU devices do (include/umbra/device/film.h). The ray generation program
// renders each pixel with the single-source placeholder pixel and writes it
// into the film with the single-source film
// (see include/umbra/device/single_source.h for code that compiles for the
// CPU and CUDA alike). The other programs find the first hit: a triangle's,
// or a light shape's, which an intersection program meets in the light's
// own space. See pipeline.h for how OptiX runs these programs and traverses
// the IAS, and include/umbra/device/camera_rays.h for the rays.

#include <Imath/ImathVec.h>
#include <optix.h>

#include <cstdint>

#include "launch.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/film.h"
#include "umbra/device/light_shapes.h"

// The launch's parameters, in constant memory, which OptiX fills from the
// LaunchParams the host wrote before each launch; its name is the one the
// pipeline's compile options give (pipeline.cc).
extern "C" {
__constant__ umbra::device::gpu::backend::LaunchParams params;
}

namespace umbra::device::gpu::backend {
namespace {

// `vector` as CUDA's float3, which OptiX's intrinsics take.
__device__ float3 Float3Of(const Imath::V3f& vector) {
  return make_float3(vector.x, vector.y, vector.z);
}

// `vector`, from OptiX's intrinsics, as Imath's vector.
__device__ Imath::V3f V3fOf(float3 vector) {
  return {vector.x, vector.y, vector.z};
}

// The first hit of `ray` in the IAS: its distance, kNoHit when it meets
// nothing, and its normal in world space, facing the ray. The payload
// starts as a miss, which the miss program leaves alone, and a closest-hit
// program overwrites it through ReportHit. The ray carries its time, so a
// moving instance or a deforming GAS is met where it is at that time; it
// sees every instance (mask 0xFF), skips any-hit programs, and uses SBT
// offset 0, stride 1 and miss record 0, so the hit record is the
// instance's SBT offset.
__device__ device::FirstHit TraceRay(const device::CameraRay& ray) {
  unsigned int distance = __float_as_uint(device::kNoHit);
  unsigned int normal_x = 0;
  unsigned int normal_y = 0;
  unsigned int normal_z = 0;
  optixTrace(params.top, Float3Of(ray.origin), Float3Of(ray.direction),
             ray.t_min, ray.t_max, ray.time, OptixVisibilityMask(0xFF),
             OPTIX_RAY_FLAG_DISABLE_ANYHIT, 0, 1, 0, distance, normal_x,
             normal_y, normal_z);
  return {
      .distance = __uint_as_float(distance),
      .normal =
          {
              __uint_as_float(normal_x),
              __uint_as_float(normal_y),
              __uint_as_float(normal_z),
          },
  };
}

// Reports the hit at the current distance, whose normal in object space is
// `normal`, into the payload: in world space, of unit length, facing the
// ray. optixGetRayTmax is the accepted hit's t, the same in every space and
// a distance in meters, since camera rays have a unit direction in world
// space. The normal reaches world space by the inverse transpose of the
// instance's transform at the ray's time
// (include/umbra/device/transforms.h), and is flipped when it points along
// the ray, so the geometric normal faces the viewer whichever way the
// triangle winds.
__device__ void ReportHit(float3 normal) {
  const Imath::V3f world =
      V3fOf(optixTransformNormalFromObjectToWorldSpace(normal)).normalized();
  const Imath::V3f faced =
      world.dot(V3fOf(optixGetWorldRayDirection())) > 0.0F ? -world : world;
  optixSetPayload_0(__float_as_uint(optixGetRayTmax()));
  optixSetPayload_1(__float_as_uint(faced.x));
  optixSetPayload_2(__float_as_uint(faced.y));
  optixSetPayload_3(__float_as_uint(faced.z));
}

}  // namespace
}  // namespace umbra::device::gpu::backend

// The programs, by the names the pipeline looks them up with (pipeline.cc);
// OptiX knows each program's kind by the prefix of its name.
// NOLINTBEGIN(readability-identifier-naming): OptiX's semantic prefixes.

// The ray generation program: one thread per pixel of a tile, one tile per
// layer of the launch. It averages the pixel's samples with the
// single-source placeholder pixel, tracing each camera ray through TraceRay,
// and writes the pixel's value into every plane of the film.
extern "C" __global__ void __raygen__placeholder() {
  const uint3 index = optixGetLaunchIndex();
  const auto* const tiles =
      reinterpret_cast<const umbra::device::PixelWindow*>(params.tiles);
  // Layer z of the launch is the z-th tile of the batch; (x, y) is a pixel
  // from its top-left corner. A launch is always kTileSize wide and high,
  // so the threads past a smaller tile's right or bottom edge return.
  const umbra::device::PixelWindow& tile = tiles[index.z];
  const std::int32_t column = tile.x_min + static_cast<std::int32_t>(index.x);
  const std::int32_t row = tile.y_min + static_cast<std::int32_t>(index.y);
  if (column >= tile.x_end || row >= tile.y_end) {
    return;
  }
  const umbra::device::PixelSampling sampling{
      .camera = &params.camera,
      .sampler_cache = reinterpret_cast<const void*>(params.sampler_cache),
      .samples_per_pixel = params.samples_per_pixel,
  };
  // A lambda, which the program calls directly, as OptiX requires.
  const auto trace = [](const umbra::device::CameraRay& ray) {
    return umbra::device::gpu::backend::TraceRay(ray);
  };
  umbra::device::WritePixel(
      umbra::device::PlaceholderPixel(sampling, column, row, trace),
      umbra::device::PixelIndex(params.window, column, row), params.layout,
      {reinterpret_cast<float*>(params.film), params.layout.floats});
}

// The miss program: the payload keeps the miss TraceRay set.
extern "C" __global__ void __miss__placeholder() {}

// The closest-hit program of triangles. The geometric normal of a triangle
// with vertices p0, p1, p2 is (p1 − p0) × (p2 − p0): it points to the side
// from which the vertices wind counter-clockwise. OptiX gives the vertices
// in object space, at the ray's time for a deforming GAS.
extern "C" __global__ void __closesthit__triangle() {
  float3 vertices[3];
  optixGetTriangleVertexData(vertices);
  const Imath::V3f first(vertices[1].x - vertices[0].x,
                         vertices[1].y - vertices[0].y,
                         vertices[1].z - vertices[0].z);
  const Imath::V3f second(vertices[2].x - vertices[0].x,
                          vertices[2].y - vertices[0].y,
                          vertices[2].z - vertices[0].z);
  umbra::device::gpu::backend::ReportHit(
      umbra::device::gpu::backend::Float3Of(first.cross(second)));
}

// The intersection program of the lights' shapes, which OptiX runs when the
// ray enters the box of a light's GAS. It intersects the ray, in the
// light's own space, with the light's shape, found by the instance id,
// which is the light's id, and reports the hit's t, with the shape's normal
// in the light's space as three attributes. OptiX accepts the hit only
// when t lies within the ray's current interval.
extern "C" __global__ void __intersection__light_shape() {
  const auto* const shapes =
      reinterpret_cast<const umbra::device::LightShape*>(params.light_shapes);
  const umbra::device::ShapeRay ray{
      .origin = umbra::device::gpu::backend::V3fOf(optixGetObjectRayOrigin()),
      .direction =
          umbra::device::gpu::backend::V3fOf(optixGetObjectRayDirection()),
      .t_min = optixGetRayTmin(),
      .t_max = optixGetRayTmax(),
  };
  const umbra::device::ShapeHit hit =
      umbra::device::Intersect(shapes[optixGetInstanceId()], ray);
  if (umbra::device::IsHit(hit)) {
    optixReportIntersection(hit.distance, 0, __float_as_uint(hit.normal.x),
                            __float_as_uint(hit.normal.y),
                            __float_as_uint(hit.normal.z));
  }
}

// The closest-hit program of the lights' shapes: reports the normal the
// intersection program handed over.
extern "C" __global__ void __closesthit__light() {
  umbra::device::gpu::backend::ReportHit(
      make_float3(__uint_as_float(optixGetAttribute_0()),
                  __uint_as_float(optixGetAttribute_1()),
                  __uint_as_float(optixGetAttribute_2())));
}

// NOLINTEND(readability-identifier-naming)
