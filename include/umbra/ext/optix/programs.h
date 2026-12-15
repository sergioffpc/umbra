// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra's OptiX programs read and write of a ray's parameter t, typed
// (include/umbra/math/ray.h): the trace of a ray, the range of t the current
// ray is traced over, the report of an intersection, and t as the 32 bits of
// a payload register. OptiX holds t as a float, which counts lengths of the
// ray's direction, whatever its length; each function here converts it once,
// beside the intrinsic that takes it, so that no program reads or writes the
// raw number (docs/adr/0069-quantities-carry-their-unit.md). Part of the
// OptiX bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// Device code, for nvcc only: a program includes it after <optix.h>. Every
// function is inlined into the program that calls it, as OptiX asks of the
// callers of its intrinsics, and costs nothing over the intrinsic. See
// src/device/gpu/backend/pipeline.h for the programs and how OptiX runs them.

#pragma once

#include <optix.h>

#include "umbra/core/safety.h"
#include "umbra/math/ray.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::optix {

// What a trace does besides finding the nearest hit: which instances it
// sees, its flags, and the shader binding table's records it runs.
struct TraceOptions {
  // The instances it sees: those whose mask shares a bit with this one.
  OptixVisibilityMask mask;
  // OptixRayFlags, joined.
  unsigned int flags;
  // The offset of the hit records among those of an instance.
  unsigned int sbt_offset;
  // The records between two geometries of a GAS.
  unsigned int sbt_stride;
  // The index of the miss record.
  unsigned int miss_record;
};

// Traces the ray from `origin` along `direction`, both in world space, at
// `time`, from 0 when the shutter opens to 1 when it closes, through `top`:
// it meets what lies from `t_min` to `t_max`, both included. The programs it
// runs read and write `payload`, up to 32 registers.
template <typename... Payload>
__device__ __forceinline__ void Trace(OptixTraversableHandle top, float3 origin,
                                      float3 direction,
                                      math::RayParameter<float> t_min,
                                      math::RayParameter<float> t_max,
                                      float time, const TraceOptions& options,
                                      Payload&... payload) {
  optixTrace(top, origin, direction, t_min.Value(), t_max.Value(), time,
             options.mask, options.flags, options.sbt_offset,
             options.sbt_stride, options.miss_record, payload...);
}

// The nearest t at which the current ray may meet something.
__device__ __forceinline__ math::RayParameter<float> RayMin() {
  return math::RayParameter<float>(optixGetRayTmin());
}

// The farthest t at which the current ray may still meet something: in an
// intersection program, the nearest hit so far, and in a closest-hit
// program, the hit itself. It is the same in every space.
__device__ __forceinline__ math::RayParameter<float> RayMax() {
  return math::RayParameter<float>(optixGetRayTmax());
}

// Reports that the current ray meets the primitive at `parameter`, with the
// hit kind `kind` and `attributes`, up to 8 registers, for the programs that
// take the hit. OptiX accepts it only within the ray's range; whether it did.
template <typename... Attributes>
__device__ __forceinline__ bool ReportIntersection(
    math::RayParameter<float> parameter, unsigned int kind,
    Attributes... attributes) {
  return optixReportIntersection(parameter.Value(), kind, attributes...);
}

// `parameter` as the bits of a payload register.
__device__ __forceinline__ unsigned int PayloadOf(
    math::RayParameter<float> parameter) {
  return __float_as_uint(parameter.Value());
}

// The parameter whose bits a payload register holds: PayloadOf's inverse.
__device__ __forceinline__ math::RayParameter<float> ParameterOf(
    unsigned int payload) {
  return math::RayParameter<float>(__uint_as_float(payload));
}

}  // namespace umbra::ext::optix

UMBRA_ASSUME_NONNULL_END
