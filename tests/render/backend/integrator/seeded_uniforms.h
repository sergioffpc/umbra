// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The uniforms that the statistical tests of the physical properties draw.
// They are a pseudo-random stream from a seed fixed in the source. So every
// run draws the same numbers.
//
// A statistical test rejects a correct routine now and then by chance, at
// its significance level. With a fixed seed, a test passes on every run or
// fails on every run. So a failure is never a flake. A test that passes
// keeps passing until the code it checks changes.
//
// To check other numbers, change kTestSeed. A test that passes on most
// seeds but fails on one has met the chance that its significance level
// allows.
//
// The tests draw independent uniforms, not the sampler's low-discrepancy
// sequence (include/umbra/render/backend/sampler/sampler.h). A goodness-of-fit
// test assumes independent samples. The sampler's samples spread more evenly
// than chance. They would hide a wrong density behind too good a fit.
//
// Source:
// - Makoto Matsumoto and Takuji Nishimura, "Mersenne Twister: A
//   623-Dimensionally Equidistributed Uniform Pseudo-Random Number
//   Generator", ACM Transactions on Modeling and Computer Simulation 8(1),
//   1998, doi:10.1145/272991.272995. It is std::mt19937_64, whose output
//   the C++ standard fixes for every implementation.

#pragma once

#include <cstdint>
#include <random>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The seed of every statistical test of the physical properties.
inline constexpr std::uint64_t kTestSeed = 0x756d627261U;

// A stream of independent uniforms in [0, 1), the same on every run.
class SeededUniforms {
 public:
  // The stream of kTestSeed.
  SeededUniforms() = default;

  // The next uniform. It keeps the engine's top 24 bits, a float's
  // precision. So every value is exact in float, and none rounds up to 1.
  float Next() {
    constexpr int kDroppedBits = 40;
    constexpr float kStep = 0x1p-24F;
    return static_cast<float>(engine_() >> kDroppedBits) * kStep;
  }
  // The next two uniforms, as a sampling routine of the plane takes them.
  base::math::Point2f<base::math::UnitSquare> NextPair() {
    const float first = Next();
    return {first, Next()};
  }

 private:
  // The Mersenne Twister. The C++ standard fixes its sequence for a seed.
  std::mt19937_64 engine_{kTestSeed};
};

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
