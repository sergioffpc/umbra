// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the programs on the GPU carry umbra's points, vectors and transforms
// into OptiX's intrinsics and back. OptiX takes and gives them as bare
// floats: CUDA's float3, and the 12 numbers of a 3×4 matrix. umbra's values
// carry their space
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md), and each
// function here is where one leaves its type or comes back into it.
//
// This is GPU code, which only nvcc compiles, into wavefront.cu.

#pragma once

#include <optix.h>

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The components of `value`, a point, a vector or a direction, as CUDA's
// float3, which OptiX's intrinsics take. Here a value leaves its type for
// OptiX.
template <typename Value>
__device__ inline float3 Float3Of(const Value& value) {
  return make_float3(value.x(), value.y(), value.z());
}

// `numbers`, from OptiX's intrinsics, as the point or vector Value of the
// space that OptiX gives them in. Here a value comes back from OptiX into its
// type.
template <typename Value>
__device__ inline Value ValueOf(float3 numbers) {
  return Value(numbers.x, numbers.y, numbers.z);
}

// The transform that carries what OptiX traverses to the world at the ray's
// time. OptiX gives its 3×4 rows for column vectors. umbra's transform is
// for row vectors, so its matrix is their transpose (rows.h).
template <typename Space>
__device__ inline base::math::Transformf<Space, base::math::World>
ObjectToWorld() {
  float rows[12];
  optixGetObjectToWorldTransformMatrix(rows);
  const std::array<float, 16> numbers{
      rows[0], rows[4], rows[8],  0.0F,  //
      rows[1], rows[5], rows[9],  0.0F,  //
      rows[2], rows[6], rows[10], 0.0F,  //
      rows[3], rows[7], rows[11], 1.0F,
  };
  return base::math::Transformf<Space, base::math::World>::FromRows(numbers);
}

// The world's direction of the current ray.
__device__ inline base::math::Vectorf<base::math::World> RayDirection() {
  return ValueOf<base::math::Vectorf<base::math::World>>(
      optixGetWorldRayDirection());
}

// The world's origin of the current ray.
__device__ inline base::math::Pointf<base::math::World> RayOrigin() {
  return ValueOf<base::math::Pointf<base::math::World>>(
      optixGetWorldRayOrigin());
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
