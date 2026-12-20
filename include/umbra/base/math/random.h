// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A seeded sequence of pseudo-random numbers, which forwards to Imath's
// Rand48 (docs/adr/0067-the-rest-of-imath-carries-its-space.md). The same
// seed gives the same numbers on every machine and build. A benchmark's
// scene needs that, so that two runs time the same work. It is host code.
//
// It is not the renderer's sampling. The samples of a render come from
// low-discrepancy sequences (include/umbra/render/backend/sampler/sampler.h).
// Those cover the sample space far more evenly than independent numbers do.

#pragma once

#include <Imath/ImathRandom.h>

#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// The 48-bit linear congruential generator of POSIX's drand48, as Imath's
// Rand48 implements it.
class Random48 {
 public:
  // The sequence of `seed`.
  explicit Random48(std::uint64_t seed)
      // NOLINTNEXTLINE(google-runtime-int): Imath's Rand48 takes one.
      : random_(static_cast<unsigned long>(seed)) {}

  // The next number of the sequence, uniform in [`low`, `high`).
  [[nodiscard]] double Next(double low, double high) {
    return random_.nextf(low, high);
  }

 private:
  // The generator, and its state.
  Imath::Rand48 random_;
};

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
