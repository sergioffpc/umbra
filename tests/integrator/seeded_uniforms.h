// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The uniforms the statistical tests of the physical properties draw: a
// pseudo-random stream from a seed fixed in the source, so that every run
// draws the same numbers. A statistical test rejects a correct routine now
// and then by chance, at its significance level; with a fixed seed it
// either passes on every run or fails on every run, so a failure is never a
// flake, and a test that passes keeps passing until the code it checks
// changes. Another seed checks other numbers: a test that passes on most
// seeds but fails on one has met the chance its significance level allows.
//
// The tests draw independent uniforms, not the sampler's low-discrepancy
// sequence (include/umbra/sampling/sampler.h): a goodness-of-fit test
// assumes independent samples, and the sampler's are spread more evenly
// than chance, which would hide a wrong density behind too good a fit.
//
// Source:
// - Makoto Matsumoto and Takuji Nishimura, "Mersenne Twister: A
//   623-Dimensionally Equidistributed Uniform Pseudo-Random Number
//   Generator", ACM Transactions on Modeling and Computer Simulation 8(1),
//   1998, doi:10.1145/272991.272995; std::mt19937_64, whose output the C++
//   standard fixes for every implementation.

#pragma once

#include <Imath/ImathVec.h>

#include <cstdint>
#include <random>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// The seed of every statistical test of the physical properties.
inline constexpr std::uint64_t kTestSeed = 0x756d627261U;

// A stream of independent uniforms in [0, 1), the same on every run.
class SeededUniforms {
 public:
  // The stream of kTestSeed.
  SeededUniforms() = default;
  // The stream of `seed`, to check other numbers.
  explicit SeededUniforms(std::uint64_t seed) : engine_(seed) {}

  // The next uniform: the engine's top 24 bits, a float's precision, so
  // that every value is exact in float and none rounds up to 1.
  float Next() {
    constexpr int kDroppedBits = 40;
    constexpr float kStep = 0x1p-24F;
    return static_cast<float>(engine_() >> kDroppedBits) * kStep;
  }
  // The next two uniforms, as a sampling routine of the plane takes them.
  Imath::V2f NextPair() {
    const float first = Next();
    return {first, Next()};
  }

 private:
  // The Mersenne Twister, whose sequence the standard fixes for a seed.
  std::mt19937_64 engine_{kTestSeed};
};

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
