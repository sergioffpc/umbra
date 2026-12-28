// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU device keeps the light samples of a learning phase
// (include/umbra/contract/pass/learning.h) as it traces the paths of a small
// image.
//
// Each path keeps a record of each of its first
// contract::pass::kMostSampledBounces bounces, and its light samples come from
// the records once it has ended
// (include/umbra/render/backend/integrator/light_samples.h explains how). The
// stages of the wavefront (paths.h) do the steps of that file as they go:
//
//   stage        what it keeps
//   2 camera     no record yet
//   3 intersect  before the ray: the path's light, into the record of the
//                bounce before; after it: how far the ray went
//   4 shade      the record of a bounce after which the path goes on
//   6 finish     both, bounce after bounce, as stages 3 and 4
//   7 gather     each path's samples, from its records and its light
//
// The light of a path changes between the shade of bounce k and the trace of
// bounce k + 1 only by the light that its shadow ray adds. So the light that
// stage 3 finds before the ray of bounce k + 1 is the path's light once the
// shadow rays of bounce k are traced, as the record wants.
//
// The records lie in the GPU's memory, kMostSampledBounces per path of a wave,
// by the path's place in the wave. A thread of stage 7 keeps the samples of
// its pixel's paths, takes a run of places in the output with one atomic add
// per path, and writes them there. So the samples of a path depend on the path
// alone, as on a CPU device; only their order in the output does not.
//
// The host allocates the records and the output before the learning render,
// with room for every sample that the batch may keep. A render of an image
// keeps no record: its LearningArrays are all null.

#pragma once

#include <cstdint>

#include "paths.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/integrator/light_samples.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// Where a learning render keeps its records and its light samples, in the
// GPU's memory. All null, and no room, in the render of an image.
struct LearningArrays {
  // kMostSampledBounces records per path of a wave, path after path.
  render::backend::integrator::BounceRecord* UMBRA_NULLABLE records = nullptr;
  // How many records each path of the wave holds.
  std::uint32_t* UMBRA_NULLABLE recorded = nullptr;
  // The light samples of the batch, as stage 7 keeps them.
  contract::pass::LightSample* UMBRA_NULLABLE samples = nullptr;
  // How many samples `samples` has room for.
  std::uint64_t room = 0;
};

// The paths of the widest wave of a batch of `total` samples: those whose
// records a learning render needs.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint32_t LearningPaths(
    std::uint64_t total) UMBRA_NONBLOCKING {
  return static_cast<std::uint32_t>(total < kPathCapacity ? total
                                                          : kPathCapacity);
}

// The most light samples that a batch of `total` samples keeps: one per
// bounce that a path records.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint64_t LearningRoom(
    std::uint64_t total) UMBRA_NONBLOCKING {
  return total * contract::pass::kMostSampledBounces;
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
