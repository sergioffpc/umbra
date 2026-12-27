// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device keeps the light samples of a learning phase
// (include/umbra/contract/pass/learning.h) as it traces the paths of a small
// image.
//
// The problem. A light sample says how much light came back along the
// direction that a bounce drew. A path adds its light forward: each light it
// finds is added to the one sum it carries, weighed by its throughput β, the
// share of that light that reaches the camera. When the path is at a bounce,
// the light that will come back along the new direction is not found yet.
//
// The solution. Each path keeps a record of each of its first
// contract::pass::kMostSampledBounces bounces, and the light comes from the
// records once the path has ended:
//
//   camera ─▶ bounce 0 ─▶ bounce 1 ─▶ bounce 2 ─▶ ... ─▶ the path ends
//             record 0    record 1    record 2
//
// 1. At bounce k, the record keeps where the bounce was, the direction that it
//    drew, the density of that direction, and β after the bounce, βₖ₊₁.
// 2. Once the shadow rays of bounce k are traced, the record keeps the path's
//    light so far, Lₖ. That light reached the camera by bounce k and before,
//    and none of it came along the new direction.
// 3. The next ray's hit gives the record its distance: how far the light came
//    from. A ray that meets nothing gives infinity.
// 4. When the path has ended, its light is L. All that it gained after
//    record k, L − Lₖ, came back along the direction of bounce k, weighed by
//    βₖ₊₁. So the light that came back along it is, at each wavelength,
//
//      (L − Lₖ) / βₖ₊₁
//
//    The sample holds the mean of the four wavelengths whose β is above 0.
//
// The records of a thread's paths lie in a buffer of the thread's own, which
// the device allocates before the render. A path keeps no record past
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
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What a path keeps of one of its bounces (see the file's description).
struct BounceRecord {
  // Where the bounce was.
  base::math::Pointf<base::math::World> position;
  // The direction it drew, of unit length.
  base::math::Vectorf<base::math::World> direction;
  // The density per steradian with which it drew the direction.
  float density = 0.0F;
  // How far the light came from, once the next ray is traced: the hit's
  // distance, or infinity.
  base::quantity::Meters<float> distance;
  // β after the bounce.
  render::backend::spectrum::SampledSpectrum throughput;
  // The path's light once the shadow rays of the bounce are traced.
  render::backend::spectrum::SampledSpectrum light;
};

// The records of the paths of one wave of one thread.
struct BounceRecords {
  // The records of each path, by bounce.
  std::array<std::array<BounceRecord, contract::pass::kMostSampledBounces>,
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
