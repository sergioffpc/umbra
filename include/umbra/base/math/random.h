// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A sequence of random-looking numbers that can be repeated. It is for the
// scenes of the benchmarks.
//
// The problem. A benchmark times how fast umbra renders a scene. Some of its
// scenes place their objects at random. If each run placed them elsewhere, two
// runs would time different work, and could not be compared.
//
// The solution. The numbers are pseudo-random: they look random, but a fixed
// rule computes each one from the one before. The seed is the number that the
// rule starts from. The same seed gives the same numbers, on every machine and
// in every build. The generator is Imath's Rand48
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). It is host code.
//
// The samples of a render do not come from here. They come from sequences that
// are made to spread evenly, with fewer gaps and clumps than independent
// numbers have (include/umbra/render/backend/sampler/sampler.h).

#pragma once

#include <Imath/ImathRandom.h>

#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// The generator of POSIX's drand48, as Imath's Rand48 implements it. It holds
// one number of 48 bits. For each new one, it multiplies that number by a
// constant, adds another constant, and keeps the last 48 bits. This is called a
// linear congruential generator.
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
