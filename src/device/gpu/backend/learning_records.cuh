// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the stages of a learning render do on the GPU to keep the light
// samples of their paths. learning.h says which stage keeps what, and
// include/umbra/render/backend/integrator/light_samples.h owns the bounce
// record and its math.
//
// Each function does nothing in the render of an image, whose LearningArrays
// are all null. A path's records lie at its place in the wave, and only its
// own thread reads or writes them. The light samples of all the paths share
// one output, in which each path takes its places with one atomic add.
//
// This is GPU code, which only nvcc compiles, into wavefront.cu.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "learning.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/integrator/indirect_light.h"
#include "umbra/render/backend/integrator/light_samples.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Whether `learning` is that of a learning render, whose paths keep their
// light samples.
__device__ inline bool IsLearning(const LearningArrays& learning) {
  return learning.records != nullptr;
}

// The kMostSampledBounces records of `path`.
__device__ inline std::span<render::backend::integrator::BounceRecord,
                            contract::pass::kMostSampledBounces>
RecordsOf(const LearningArrays& learning, std::uint32_t path) {
  return std::span<render::backend::integrator::BounceRecord,
                   contract::pass::kMostSampledBounces>(
      learning.records + (static_cast<std::uint64_t>(path) *
                          contract::pass::kMostSampledBounces),
      contract::pass::kMostSampledBounces);
}

// Starts `path` with no record, as its camera ray is made.
__device__ inline void StartRecords(const LearningArrays& learning,
                                    std::uint32_t path) {
  if (IsLearning(learning)) {
    learning.recorded[path] = 0;
  }
}

// Ends the last record of `path` as its ray, traced after `bounces` bounces,
// goes `distance` (render::backend::integrator::LightDistance): the record of
// the bounce before the ray keeps `light`, the path's light before the ray,
// and the distance (render::backend::integrator::EndRecord).
__device__ inline void EndRecord(
    const LearningArrays& learning, std::uint32_t path, std::uint32_t bounces,
    const render::backend::spectrum::SampledSpectrum& light,
    base::quantity::Meters<float> distance) {
  if (!IsLearning(learning)) {
    return;
  }
  render::backend::integrator::EndRecord(
      RecordsOf(learning, path),
      render::backend::integrator::BounceCount(learning.recorded[path]),
      render::backend::integrator::BounceCount(bounces), light, distance);
}

// Keeps a record of the bounce of `path` after `bounces` bounces, which drew
// `next`, unless the path has its most records.
__device__ inline void KeepBounce(
    const LearningArrays& learning, std::uint32_t path, std::uint32_t bounces,
    const render::backend::integrator::Continuation& next) {
  if (!IsLearning(learning) ||
      !render::backend::integrator::IsRecordedBounce(
          render::backend::integrator::BounceCount(bounces))) {
    return;
  }
  RecordsOf(learning, path)[bounces] = render::backend::integrator::RecordOf(
      next.origin, next.direction.AsVector(), next.bounce.scattering,
      next.bounce.path.throughput);
  learning.recorded[path] = bounces + 1;
}

// Turns the records of `path` into light samples, from `light`, the light
// that the path ended with, and puts them into the output. `taken` counts
// the samples that the output holds, and the path takes its places with one
// atomic add on it. A record whose numbers break the rules of a light sample
// gives none.
__device__ inline void KeepSamples(
    const LearningArrays& learning, std::uint32_t path,
    const render::backend::spectrum::SampledSpectrum& light,
    std::uint64_t& taken) {
  if (!IsLearning(learning)) {
    return;
  }
  std::array<contract::pass::LightSample, contract::pass::kMostSampledBounces>
      kept;
  const std::uint32_t count = render::backend::integrator::KeepLightSamples(
      std::span<const render::backend::integrator::BounceRecord>(
          RecordsOf(learning, path))
          .first(learning.recorded[path]),
      light, kept);
  if (count == 0) {
    return;
  }
  const auto first = static_cast<std::uint64_t>(
      atomicAdd(reinterpret_cast<unsigned long long*>(&taken),
                static_cast<unsigned long long>(count)));
  UMBRA_ASSERT(first + count <= learning.room,
               "a learning render has the room of LightSampleRoom for its "
               "paths, and a path keeps at most kMostSampledBounces samples");
  for (std::uint32_t sample = 0; sample < count; ++sample) {
    learning.samples[first + sample] = kept[sample];
  }
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
