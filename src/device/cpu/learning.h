// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device keeps the light samples of a learning phase
// (include/umbra/contract/pass/learning.h) as it traces the paths of a small
// image.
//
// Each path keeps a record of each of its first
// contract::pass::kMostSampledBounces bounces, and its light samples come from
// the records once it has ended
// (include/umbra/render/backend/integrator/light_samples.h explains how).
//
// The records of a thread's paths lie in a buffer of the thread's own, which
// the device allocates before the render, and which the thread's path buffer
// points at during a learning render (PathBuffer::records). The stages keep
// them as they go: stage 3 starts the record of a bounce after which the path
// goes on, stage 2 ends it as it traces the next ray, and stage 5 turns the
// records into light samples. A path keeps no record past
// kMostSampledBounces. So the samples of a path do not depend on the thread
// that traced it, or on the number of threads, and nothing is dropped by the
// order in which the threads finish.

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "paths.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/integrator/light_samples.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The records of the paths of one wave of one thread.
struct BounceRecords {
  // The records of each path, by bounce.
  std::array<std::array<render::backend::integrator::BounceRecord,
                        contract::pass::kMostSampledBounces>,
             kPathsPerWave>
      bounces{};
  // How many records each path holds.
  std::array<std::uint8_t, kPathsPerWave> recorded{};
  // The samples of the wave, before they go to the output.
  std::array<contract::pass::LightSample,
             std::size_t{kPathsPerWave} * contract::pass::kMostSampledBounces>
      samples{};
};

// Where the threads of a learning render put their samples: an array that
// has room for every sample that the render may keep, and the next free
// place in it.
struct LearningOutput {
  // The samples. Each wave takes a run of places with one atomic add.
  std::span<contract::pass::LightSample> samples;
  // The first place no wave has taken.
  std::atomic<std::size_t> taken{0};
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
