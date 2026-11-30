// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator's OptiX programs, compiled by nvcc to PTX and
// by the driver's OptiX when a device first renders. The integrator is a
// placeholder: it writes for each pixel the direct light its camera rays'
// first hits reflect, or what a light they meet emits, the base color of
// what they meet, and the first hit's depth and normal, as the CPU devices
// do (include/umbra/device/film.h, include/umbra/device/direct_light.h).
// A triangle's base color is its material's, which the closest-hit program
// finds through the prototype's materials and the base colors of the
// materials, uploaded by id at each commit
// (include/umbra/device/base_color.h); a light's shape's is the light's
// color, and what it emits, the closest-hit program evaluates from the
// tables of the lights. Shadow rays stop at the first hit and run no
// closest-hit program: only the miss program tells them apart. The ray
// generation program renders each pixel's samples of a batch of passes with the
// single-source placeholder pixel and takes their mean into the film's running
// mean with the single-source film (see include/umbra/device/single_source.h
// for code that compiles for the CPU and CUDA alike). The other programs find
// the first hit: a triangle's, or a light shape's, which an intersection
// program meets in the light's own space. See pipeline.h for how OptiX runs
// these programs and traverses the IAS, and include/umbra/device/camera_rays.h
// for the rays.

#include <Imath/ImathVec.h>
#include <optix.h>

#include <cstdint>

#include "launch.h"
#include "umbra/device/base_color.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/direct_light.h"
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
// nothing, its normal in world space, facing the ray, its base color, and,
// on a light's shape, what the light emits back along it. The miss program
// sets the distance to kNoHit, and a closest-hit program writes the whole
// payload through ReportHit. The ray carries its
// time, so a moving instance or a deforming GAS is met where it is at that
// time; it sees every instance (mask 0xFF), skips any-hit programs, and uses
// SBT offset 0, stride 1 and miss record 0, so the hit record is the instance's
// SBT offset.
__device__ device::FirstHit TraceRay(const device::CameraRay& ray) {
  unsigned int distance = __float_as_uint(device::kNoHit);
  unsigned int normal_x = 0;
  unsigned int normal_y = 0;
  unsigned int normal_z = 0;
  unsigned int red = 0;
  unsigned int green = 0;
  unsigned int blue = 0;
  unsigned int emitted_red = 0;
  unsigned int emitted_green = 0;
  unsigned int emitted_blue = 0;
  unsigned int on_light = 0;
  optixTrace(params.top, Float3Of(ray.origin), Float3Of(ray.direction),
             ray.t_min, ray.t_max, ray.time, OptixVisibilityMask(0xFF),
             OPTIX_RAY_FLAG_DISABLE_ANYHIT, 0, 1, 0, distance, normal_x,
             normal_y, normal_z, red, green, blue, emitted_red, emitted_green,
             emitted_blue, on_light);
  return {
      .distance = __uint_as_float(distance),
      .normal =
          {
              __uint_as_float(normal_x),
              __uint_as_float(normal_y),
              __uint_as_float(normal_z),
          },
      .base_color =
          {
              __uint_as_float(red),
              __uint_as_float(green),
              __uint_as_float(blue),
          },
      .surface = on_light != 0 ? device::HitSurface::kLight
                               : device::HitSurface::kTriangle,
      .emitted =
          {
              __uint_as_float(emitted_red),
              __uint_as_float(emitted_green),
              __uint_as_float(emitted_blue),
          },
  };
}

// Whether `ray` meets anything in the IAS within its range: the payload
// starts as a hit, distance 0, which only the miss program changes, to
// kNoHit. The trace stops at the first hit it finds, nearest or not, and
// runs no closest-hit program, since only whether there is one matters.
__device__ bool IsOccluded(const device::ShadowRay& ray) {
  unsigned int distance = 0;
  optixTrace(params.top, Float3Of(ray.origin), Float3Of(ray.direction), 0.0F,
             ray.t_max, ray.time, OptixVisibilityMask(0xFF),
             OPTIX_RAY_FLAG_DISABLE_ANYHIT |
                 OPTIX_RAY_FLAG_TERMINATE_ON_FIRST_HIT |
                 OPTIX_RAY_FLAG_DISABLE_CLOSESTHIT,
             0, 1, 0, distance);
  return __uint_as_float(distance) != device::kNoHit;
}

// The lights, as the integrator reads them, from their tables in the GPU's
// memory.
__device__ device::SceneLights LightsOf(const LaunchParams& launch) {
  return {
      .lights = {reinterpret_cast<const device::LightEmission*>(
                     launch.light_emissions),
                 launch.light_emission_count},
      .instances = {reinterpret_cast<const device::LightInstance*>(
                        launch.light_instances),
                    launch.light_instance_count},
      .keys = {reinterpret_cast<const Imath::M44f*>(launch.light_keys),
               launch.light_key_count},
  };
}

// The `index`-th element of the array of T at `address` in the GPU's
// memory, which the caller has checked lies within it.
template <typename T>
__device__ T Load(CUdeviceptr address, std::uint32_t index) {
  return reinterpret_cast<const T*>(address)[index];
}

// The base color of the triangle the current hit is on: the base color of
// its material, found by the instance id, which is the prototype's id, and
// the primitive index, the triangle's. A prototype or a material out of the
// tables, or a prototype without materials, shows the fallback material's.
__device__ Imath::V3f TriangleBaseColor() {
  const Imath::V3f fallback(device::kFallbackBaseColor);
  const unsigned int prototype = optixGetInstanceId();
  if (prototype >= params.prototype_count) {
    return fallback;
  }
  const PrototypeMaterials held =
      Load<PrototypeMaterials>(params.prototype_materials, prototype);
  std::uint32_t index = 0;
  if (held.triangle_count > 0) {
    const unsigned int triangle = optixGetPrimitiveIndex();
    if (triangle >= held.triangle_count) {
      return fallback;
    }
    index = Load<std::uint32_t>(held.triangle_materials, triangle);
  }
  if (index >= held.material_count) {
    return fallback;
  }
  // A device::MaterialId is its 32-bit number.
  const std::uint32_t material = Load<std::uint32_t>(held.materials, index);
  return material < params.base_color_count
             ? Load<Imath::V3f>(params.base_colors, material)
             : fallback;
}

// Reports the hit at the current distance, whose normal in object space is
// `normal`, into the payload: in world space, of unit length, facing the
// ray. optixGetRayTmax is the accepted hit's t, the same in every space and
// a distance in meters, since camera rays have a unit direction in world
// space. The normal reaches world space by the inverse transpose of the
// instance's transform at the ray's time
// (include/umbra/device/transforms.h), and is flipped when it points along
// the ray, so the geometric normal faces the viewer whichever way the
// triangle winds. `color` is the base color of what it hit, and `emitted`
// what a light whose shape it hit emits back along the ray, if it hit one.
__device__ void ReportHit(float3 normal, const Imath::V3f& color,
                          const Imath::V3f* emitted) {
  const Imath::V3f world =
      V3fOf(optixTransformNormalFromObjectToWorldSpace(normal)).normalized();
  const Imath::V3f faced =
      world.dot(V3fOf(optixGetWorldRayDirection())) > 0.0F ? -world : world;
  optixSetPayload_0(__float_as_uint(optixGetRayTmax()));
  optixSetPayload_1(__float_as_uint(faced.x));
  optixSetPayload_2(__float_as_uint(faced.y));
  optixSetPayload_3(__float_as_uint(faced.z));
  optixSetPayload_4(__float_as_uint(color.x));
  optixSetPayload_5(__float_as_uint(color.y));
  optixSetPayload_6(__float_as_uint(color.z));
  const Imath::V3f light = emitted != nullptr ? *emitted : Imath::V3f(0.0F);
  optixSetPayload_7(__float_as_uint(light.x));
  optixSetPayload_8(__float_as_uint(light.y));
  optixSetPayload_9(__float_as_uint(light.z));
  optixSetPayload_10(emitted != nullptr ? 1U : 0U);
}

// What the light whose shape the current hit is on emits back along the
// ray, from the hit point: its emission, by the instance id, which is the
// light's id, placed by the instance's transform at the ray's time, which
// OptiX gives as a 3×4 matrix for column vectors, row by row.
__device__ Imath::V3f LightEmitted() {
  const unsigned int light = optixGetInstanceId();
  if (light >= params.light_emission_count) {
    return Imath::V3f(0.0F);
  }
  float rows[12];
  optixGetObjectToWorldTransformMatrix(rows);
  const device::LightFrame frame = device::FrameOfAxes(
      {rows[0], rows[4], rows[8]}, {rows[1], rows[5], rows[9]},
      {rows[2], rows[6], rows[10]}, {rows[3], rows[7], rows[11]});
  const Imath::V3f direction = V3fOf(optixGetWorldRayDirection());
  const Imath::V3f point =
      V3fOf(optixGetWorldRayOrigin()) + (optixGetRayTmax() * direction);
  return device::EmittedRadiance(
      Load<device::LightEmission>(params.light_emissions, light), frame, point,
      -direction.normalized());
}

}  // namespace
}  // namespace umbra::device::gpu::backend

// The programs, by the names the pipeline looks them up with (pipeline.cc);
// OptiX knows each program's kind by the prefix of its name.
// NOLINTBEGIN(readability-identifier-naming): OptiX's semantic prefixes.

// The ray generation program: one thread per pixel of the data window. It
// averages the pixel's samples of the batch's passes with the single-source
// placeholder pixel, tracing each camera ray through TraceRay and each
// shadow ray through IsOccluded, and takes the average into the pixel's
// running mean in every plane of the film.
extern "C" __global__ void __raygen__placeholder() {
  const uint3 index = optixGetLaunchIndex();
  // (x, y) is a pixel from the data window's top-left corner: the launch
  // is as wide and high as the window.
  const std::int32_t column =
      params.window.x_min + static_cast<std::int32_t>(index.x);
  const std::int32_t row =
      params.window.y_min + static_cast<std::int32_t>(index.y);
  const umbra::device::PixelSampling sampling{
      .camera = &params.camera,
      .sampler_cache = reinterpret_cast<const void*>(params.sampler_cache),
      .passes = params.passes,
  };
  // A lambda, which the program calls directly, as OptiX requires.
  const auto trace = [](const umbra::device::CameraRay& ray) {
    return umbra::device::gpu::backend::TraceRay(ray);
  };
  const auto occluded = [](const umbra::device::ShadowRay& ray) {
    return umbra::device::gpu::backend::IsOccluded(ray);
  };
  umbra::device::AccumulatePixel(
      umbra::device::PlaceholderPixel(
          sampling, umbra::device::gpu::backend::LightsOf(params),
          Imath::V2i(column, row), trace, occluded),
      {.before = params.rendered, .batch = params.passes.size()},
      umbra::device::PixelIndex(params.window, column, row), params.layout,
      {reinterpret_cast<float*>(params.film), params.layout.floats});
}

// The miss program: the ray met nothing, which its distance says.
extern "C" __global__ void __miss__placeholder() {
  optixSetPayload_0(__float_as_uint(umbra::device::kNoHit));
}

// The closest-hit program of triangles. The geometric normal of a triangle
// with vertices p0, p1, p2 is (p1 − p0) × (p2 − p0): it points to the side
// from which the vertices wind counter-clockwise. OptiX gives the vertices
// in object space, at the ray's time for a deforming GAS. Its base color is
// its material's.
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
      umbra::device::gpu::backend::Float3Of(first.cross(second)),
      umbra::device::gpu::backend::TriangleBaseColor(), nullptr);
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
// intersection program handed over, the light's color, by the instance id,
// which is the light's id, and what it emits back along the ray.
extern "C" __global__ void __closesthit__light() {
  const Imath::V3f emitted = umbra::device::gpu::backend::LightEmitted();
  umbra::device::gpu::backend::ReportHit(
      make_float3(__uint_as_float(optixGetAttribute_0()),
                  __uint_as_float(optixGetAttribute_1()),
                  __uint_as_float(optixGetAttribute_2())),
      umbra::device::gpu::backend::Load<Imath::V3f>(params.light_colors,
                                                    optixGetInstanceId()),
      &emitted);
}

// NOLINTEND(readability-identifier-naming)
