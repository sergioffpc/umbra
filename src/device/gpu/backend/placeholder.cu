// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator's OptiX programs. nvcc compiles them to PTX, and
// the driver's OptiX compiles the PTX when a device first renders.
//
// The integrator is a placeholder, and shades no light. For each pixel, it
// writes the base color of what the camera rays first meet. It writes the
// first hit's depth and normal too, as the CPU devices do
// (include/umbra/integrator/placeholder.h). The color goes through its
// spectrum at each path's wavelengths.
//
// A triangle's base color is its material's. The closest-hit program finds it
// through the prototype's materials and the base colors of the materials.
// Each commit uploads both by id (include/umbra/material/base_color.h). A
// light's shape takes the light's color.
//
// The ray generation program renders each pixel's samples of a batch of
// passes with the single-source placeholder pixel. It folds their mean into
// the device film's running mean with the single-source film
// (include/umbra/film/accumulation.h). include/umbra/core/single_source.h
// explains code that compiles for the CPU and CUDA alike. The other programs
// find the first hit: a triangle's, or a light shape's. An intersection
// program meets a light's shape in the light's own space.
//
// See pipeline.h for how OptiX runs these programs and traverses the IAS. See
// include/umbra/camera/camera_rays.h for the rays.

#include <optix.h>

#include <cstdint>

#include "launch.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/device/color.h"
#include "umbra/device/film_layout.h"
#include "umbra/ext/optix/programs.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/placeholder.h"
#include "umbra/light/light_shapes.h"
#include "umbra/material/base_color.h"
#include "umbra/math/ray.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"

// The launch's parameters, in constant memory. OptiX fills them from the
// LaunchParams that the host wrote before each launch. The name is the one
// that the pipeline's compile options give (pipeline.cc).
extern "C" {
__constant__ umbra::device::gpu::backend::LaunchParams params;
}

namespace umbra::device::gpu::backend {
namespace {

// The components of `value`, a point, a vector or a direction, as CUDA's
// float3, which OptiX's intrinsics take. Here a value leaves its type for
// OptiX.
template <typename Value>
__device__ float3 Float3Of(const Value& value) {
  return make_float3(value.x(), value.y(), value.z());
}

// `numbers`, from OptiX's intrinsics, as the point or vector Value of the
// space that OptiX gives them in. Here a value comes back from OptiX into its
// type.
template <typename Value>
__device__ Value ValueOf(float3 numbers) {
  return Value(numbers.x, numbers.y, numbers.z);
}

// `kind` as the bits of a payload register.
__device__ unsigned int PayloadOf(spectrum::SpectralKind kind) {
  return static_cast<unsigned int>(kind);
}

// The first hit of `ray` in the IAS:
// - its distance, infinite when the ray meets nothing;
// - its normal in world space, facing the ray;
// - its base color, and that color's kind.
// The payload starts as a miss, with FirstHit's placeholder normal +Z. That
// normal has unit length, as every normal does. The miss program leaves the
// payload alone. A closest-hit program overwrites it through ReportHit.
// The ray carries its time, so it meets a moving instance or a deforming GAS
// where it is at that time. The ray sees every instance (mask 0xFF), and
// skips any-hit programs. It uses SBT offset 0, stride 1 and miss record 0,
// so the hit record is the instance's SBT offset.
__device__ integrator::FirstHit TraceRay(const camera::CameraRay& ray) {
  unsigned int parameter = ext::optix::PayloadOf(light::kNoHit);
  unsigned int normal_x = 0;
  unsigned int normal_y = 0;
  unsigned int normal_z = __float_as_uint(1.0F);
  unsigned int red = 0;
  unsigned int green = 0;
  unsigned int blue = 0;
  unsigned int kind = PayloadOf(spectrum::SpectralKind::kReflectance);
  ext::optix::Trace(params.top,
                    {
                        .origin = Float3Of(ray.origin),
                        .direction = Float3Of(ray.direction),
                        .t_min = ray.t_min,
                        .t_max = ray.t_max,
                        .time = ray.time,
                    },
                    {
                        .mask = OptixVisibilityMask(0xFF),
                        .flags = OPTIX_RAY_FLAG_DISABLE_ANYHIT,
                        .sbt_offset = 0,
                        .sbt_stride = 1,
                        .miss_record = 0,
                    },
                    parameter, normal_x, normal_y, normal_z, red, green, blue,
                    kind);
  return {
      .distance = math::DistanceAlong(ray.direction,
                                      ext::optix::ParameterOf(parameter)),
      .normal = math::Normalf<math::World>::Along({
          __uint_as_float(normal_x),
          __uint_as_float(normal_y),
          __uint_as_float(normal_z),
      }),
      .base_color =
          {
              .rgb =
                  {
                      __uint_as_float(red),
                      __uint_as_float(green),
                      __uint_as_float(blue),
                  },
          },
      .kind = static_cast<spectrum::SpectralKind>(kind),
  };
}

// The `index`-th element of the array of T at `address` in the GPU's
// memory. The caller has checked that the index lies within the array.
template <typename T>
__device__ T Load(CUdeviceptr address, std::uint32_t index) {
  return reinterpret_cast<const T*>(address)[index];
}

// The base color of the triangle that the current hit is on: the base color
// of its material. The instance id, which is the prototype's id, and the
// primitive index, which is the triangle's, find the material. A prototype or
// a material out of the tables shows the fallback material's color. So does
// a prototype without materials.
__device__ device::Color TriangleBaseColor() {
  const device::Color fallback{.rgb = {material::kFallbackBaseColor,
                                       material::kFallbackBaseColor,
                                       material::kFallbackBaseColor}};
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
             ? Load<device::Color>(params.base_colors, material)
             : fallback;
}

// Reports the hit at the current t into the payload. `normal` gives the
// normal's direction in OptiX's object space. That is the space of the prim
// of the instance hit, an object's or a light's. The payload gets the normal
// in world space, of unit length and facing the ray:
// 1. The inverse transpose of the instance's transform at the ray's time
//    carries the normal to world space (include/umbra/math/transform.h).
// 2. The normal is flipped when it points along the ray. So the geometric
//    normal faces the viewer whichever way the triangle winds.
// RayMax is the accepted hit's t, the same in every space. `color` is the
// base color of what the ray hit, of `kind`.
__device__ void ReportHit(float3 normal, const device::Color& color,
                          spectrum::SpectralKind kind) {
  const auto world =
      math::Normalf<math::World>::Along(ValueOf<math::Vectorf<math::World>>(
          optixTransformNormalFromObjectToWorldSpace(normal)));
  const auto direction =
      ValueOf<math::Vectorf<math::World>>(optixGetWorldRayDirection());
  // Handed over as its components, which the payload carries.
  const math::Vectorf<math::World> faced =
      (math::Dot(world, direction) > 0.0F ? -world : world).AsVector();
  optixSetPayload_0(ext::optix::PayloadOf(ext::optix::RayMax()));
  optixSetPayload_1(__float_as_uint(faced.x()));
  optixSetPayload_2(__float_as_uint(faced.y()));
  optixSetPayload_3(__float_as_uint(faced.z()));
  optixSetPayload_4(__float_as_uint(color.rgb[0]));
  optixSetPayload_5(__float_as_uint(color.rgb[1]));
  optixSetPayload_6(__float_as_uint(color.rgb[2]));
  optixSetPayload_7(PayloadOf(kind));
}

}  // namespace
}  // namespace umbra::device::gpu::backend

// The programs, by the names that the pipeline looks them up with
// (pipeline.cc). OptiX knows each program's kind by the prefix of its name.
// NOLINTBEGIN(readability-identifier-naming): OptiX's semantic prefixes.

// The ray generation program, one thread per pixel of the data window. It
// averages the pixel's samples of the batch's passes with the single-source
// placeholder pixel. It traces each camera ray through TraceRay. It folds
// the average into the pixel's running mean in every plane of the device
// film.
extern "C" __global__ void __raygen__placeholder() {
  const uint3 index = optixGetLaunchIndex();
  // (x, y) is a pixel from the data window's top-left corner. The launch is
  // as wide and high as the window.
  const std::int32_t column =
      params.window.x_min + static_cast<std::int32_t>(index.x);
  const std::int32_t row =
      params.window.y_min + static_cast<std::int32_t>(index.y);
  const umbra::integrator::PixelSampling sampling{
      .camera = &params.camera,
      .sampler_cache = reinterpret_cast<const void*>(params.sampler_cache),
      .spectral_tables =
          reinterpret_cast<const umbra::spectrum::SpectralTables*>(
              params.spectral_tables),
      .frame = params.frame,
      .passes = params.passes,
  };
  // A lambda, which the program calls directly, as OptiX requires.
  const auto trace = [](const umbra::camera::CameraRay& ray) {
    return umbra::device::gpu::backend::TraceRay(ray);
  };
  const umbra::integrator::PixelSums sums =
      umbra::integrator::PlaceholderPixel(sampling, column, row, trace);
  // A sample is dropped only after a fault, so the atomic is rare.
  if (sums.dropped() > 0) {
    atomicAdd(reinterpret_cast<unsigned long long*>(params.dropped),
              static_cast<unsigned long long>(sums.dropped()));
  }
  umbra::film::AccumulatePixel(
      umbra::film::Exposed(sums.Mean(), params.camera.exposure_scale),
      {.before = params.rendered, .batch = sums.samples()},
      umbra::device::PixelIndex(params.window, column, row), params.layout,
      {reinterpret_cast<float*>(params.film), params.layout.floats});
}

// The miss program. The payload keeps the miss that TraceRay set.
extern "C" __global__ void __miss__placeholder() {}

// The closest-hit program of triangles. The geometric normal of a triangle
// with vertices p0, p1, p2 is (p1 − p0) × (p2 − p0). It points to the side
// from which the vertices wind counter-clockwise. OptiX gives the vertices in
// object space, at the ray's time for a deforming GAS. The triangle's base
// color is its material's.
extern "C" __global__ void __closesthit__triangle() {
  float3 vertices[3];
  optixGetTriangleVertexData(vertices);
  using ObjectPoint = umbra::math::Pointf<umbra::math::Object>;
  const auto first =
      umbra::device::gpu::backend::ValueOf<ObjectPoint>(vertices[0]);
  const auto second =
      umbra::device::gpu::backend::ValueOf<ObjectPoint>(vertices[1]);
  const auto third =
      umbra::device::gpu::backend::ValueOf<ObjectPoint>(vertices[2]);
  umbra::device::gpu::backend::ReportHit(
      umbra::device::gpu::backend::Float3Of(
          umbra::math::Cross(second - first, third - first)),
      umbra::device::gpu::backend::TriangleBaseColor(),
      umbra::spectrum::SpectralKind::kReflectance);
}

// The intersection program of the lights' shapes. OptiX runs it when the ray
// enters the box of a light's GAS. It intersects the ray with the light's
// shape, in the light's own space. The instance id, which is the light's id,
// finds the shape. It reports the hit's t, with the shape's normal in the
// light's space as three attributes. OptiX accepts the hit only when t lies
// within the ray's current interval.
extern "C" __global__ void __intersection__light_shape() {
  const auto* const shapes =
      reinterpret_cast<const umbra::light::LightShape*>(params.light_shapes);
  const umbra::light::ShapeRay ray{
      .origin = umbra::device::gpu::backend::ValueOf<
          umbra::math::Pointf<umbra::math::Light>>(optixGetObjectRayOrigin()),
      .direction = umbra::device::gpu::backend::ValueOf<
          umbra::math::Vectorf<umbra::math::Light>>(
          optixGetObjectRayDirection()),
      .t_min = umbra::ext::optix::RayMin(),
      .t_max = umbra::ext::optix::RayMax(),
  };
  const umbra::light::ShapeHit hit =
      umbra::light::Intersect(shapes[optixGetInstanceId()], ray);
  if (umbra::light::IsHit(hit)) {
    // Handed over as its components, which OptiX's attributes carry.
    const umbra::math::Vectorf<umbra::math::Light> normal =
        hit.normal.AsVector();
    umbra::ext::optix::ReportIntersection(
        hit.parameter, 0, __float_as_uint(normal.x()),
        __float_as_uint(normal.y()), __float_as_uint(normal.z()));
  }
}

// The closest-hit program of the lights' shapes. It reports the normal that
// the intersection program handed over. It reports the light's color too, an
// illuminant, found by the instance id, which is the light's id.
extern "C" __global__ void __closesthit__light() {
  umbra::device::gpu::backend::ReportHit(
      make_float3(__uint_as_float(optixGetAttribute_0()),
                  __uint_as_float(optixGetAttribute_1()),
                  __uint_as_float(optixGetAttribute_2())),
      umbra::device::gpu::backend::Load<umbra::device::Color>(
          params.light_colors, optixGetInstanceId()),
      umbra::spectrum::SpectralKind::kIlluminant);
}

// NOLINTEND(readability-identifier-naming)
