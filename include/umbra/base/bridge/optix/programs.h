// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions through which umbra's programs on the GPU use OptiX. They trace
// a ray, read how far the current ray reaches, and report where it meets a
// shape. See src/device/gpu/backend/pipeline.h for the programs and how OptiX
// runs them.
//
// What the functions add. OptiX takes a place along a ray and a moment of the
// shutter as bare floats, which are easy to mix up. umbra gives each a type: a
// math::RayParameter for the place, t (include/umbra/base/math/ray.h), and a
// quantity::ShutterFraction for the moment
// (include/umbra/base/quantity/shutter_time.h). Each function here converts
// once, beside the OptiX call that takes the float. So no program reads or
// writes the raw number (docs/adr/0069-quantities-carry-their-unit.md).
//
// Payload registers. While OptiX traces a ray, it runs other programs of umbra.
// They pass values to and from the program that asked for the trace in payload
// registers, a few registers of 32 bits each. A register holds an unsigned
// integer. PayloadOf and ParameterOf put the 32 bits of a t into one and take
// them out again, unchanged.
//
// This is GPU code, which only nvcc compiles. Every function is inlined into
// the program that calls it, as OptiX asks, so it costs nothing over the OptiX
// call in it. Part of the OptiX bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <optix.h>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/quantity/shutter_time.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// A ray to trace, in world space, over one range of t.
struct Ray {
  float3 origin;
  // Of any length; t counts lengths of it.
  float3 direction;
  // The range of t it is traced over, both ends included.
  math::RayParameter<float> t_min;
  math::RayParameter<float> t_max;
  // When the ray is cast. OptiX takes the time as the fraction of the
  // shutter: 0 when the shutter opens, 1 when it closes.
  quantity::ShutterFraction time;
};

// What a trace does besides finding the nearest hit: which instances it
// sees, its flags, and which SBT records it runs.
struct TraceOptions {
  // Selects the instances the trace sees: those whose mask shares a bit
  // with this one.
  OptixVisibilityMask mask;
  // OptixRayFlags, joined with bitwise or.
  unsigned int flags;
  // The offset of the hit records among those of an instance.
  unsigned int sbt_offset;
  // The number of records from one geometry of a GAS to the next.
  unsigned int sbt_stride;
  // The index of the miss record.
  unsigned int miss_record;
};

// Traces `ray` through `top`, as `options` says. The programs the trace
// runs read and write `payload`, up to 32 registers. The ray is passed by
// value. Passed by reference, the ray makes OptiX's compiler fail with an
// internal error on the unoptimized PTX of a debug build.
template <typename... Payload>
__device__ __forceinline__ void Trace(OptixTraversableHandle top, Ray ray,
                                      const TraceOptions& options,
                                      Payload&... payload) {
  optixTrace(top, ray.origin, ray.direction, ray.t_min.Value(),
             ray.t_max.Value(), ray.time.Value(), options.mask, options.flags,
             options.sbt_offset, options.sbt_stride, options.miss_record,
             payload...);
}

// The nearest t at which the current ray may meet something.
__device__ __forceinline__ math::RayParameter<float> RayMin() {
  return math::RayParameter<float>(optixGetRayTmin());
}

// The farthest t at which the current ray may still meet something. In an
// intersection program, it is the nearest hit so far. In a closest-hit
// program, it is the hit itself. The value is the same in every space.
__device__ __forceinline__ math::RayParameter<float> RayMax() {
  return math::RayParameter<float>(optixGetRayTmax());
}

// Reports that the current ray meets the primitive at `parameter`. `kind`
// is the hit kind. The `attributes`, up to 8 registers, go to the programs
// that take the hit. OptiX ignores a report outside the ray's range.
template <typename... Attributes>
__device__ __forceinline__ void ReportIntersection(
    math::RayParameter<float> parameter, unsigned int kind,
    Attributes... attributes) {
  optixReportIntersection(parameter.Value(), kind, attributes...);
}

// `parameter` as the 32 bits of a payload register.
__device__ __forceinline__ unsigned int PayloadOf(
    math::RayParameter<float> parameter) {
  return __float_as_uint(parameter.Value());
}

// The parameter whose bits a payload register holds: PayloadOf's inverse.
__device__ __forceinline__ math::RayParameter<float> ParameterOf(
    unsigned int payload) {
  return math::RayParameter<float>(__uint_as_float(payload));
}

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
