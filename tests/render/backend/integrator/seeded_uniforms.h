// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The random numbers that the statistical tests draw. They are the same on
// every run.
//
// Why the same. A test that draws at random fails now and then by bad luck,
// though the code is right (tests/render/backend/integrator/chi_square.h). Such
// a failure would come and go. A computer's random numbers come from a formula
// that starts at a number, the seed. The seed here is fixed in the source, so
// every run draws the same numbers. A test then passes on every run or fails on
// every run, until the code that it checks changes.
//
// To check other numbers, change kTestSeed. A test that passes on most seeds
// and fails on one has met the bad luck that it allows for.
//
// Why not the renderer's own sampler. The sampler spreads its numbers more
// evenly than chance does (include/umbra/render/backend/sampler/sampler.h). The
// statistical tests compare the draws with what chance gives. Draws that are
// too even would make a wrong routine look right.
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
#include "umbra/base/quantity/uniform_number.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The seed of every statistical test.
inline constexpr std::uint64_t kTestSeed = 0x756d627261U;

// Uniform numbers (include/umbra/base/quantity/uniform_number.h), each drawn
// without regard to the others, and the same on every run.
class SeededUniforms {
 public:
  // The stream of kTestSeed.
  SeededUniforms() = default;

  // The next uniform number. It keeps the engine's top 24 bits, as many as a
  // float holds. So no value is rounded, and none rounds up to 1.
  base::quantity::UniformNumber Next() {
    constexpr int kDroppedBits = 40;
    constexpr float kStep = 0x1p-24F;
    return base::quantity::UniformNumber(
        static_cast<float>(engine_() >> kDroppedBits) * kStep);
  }
  // The next two uniform numbers, as a sampling routine of the plane takes
  // them.
  base::math::Point2f<base::math::UnitSquare> NextPair() {
    const float first = Next().Value();
    return {first, Next().Value()};
  }

 private:
  // The Mersenne Twister. The C++ standard fixes its sequence for a seed.
  std::mt19937_64 engine_{kTestSeed};
};

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
