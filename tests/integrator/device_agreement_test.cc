// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the comparison of two devices' films (see device_agreement.h),
// on films made by hand, since the devices' own comparisons need a GPU:
// rounding within the tolerance passes, values below 1 are compared
// absolutely and those above relatively, an infinite depth agrees only
// with the same infinity, and edge pixels up to the stated number pass
// while one more fails.

#include "device_agreement.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>

namespace umbra::integrator::testing {
namespace {

constexpr float kInfinity = std::numeric_limits<float>::infinity();

// Two RGB films of two pixels that differ by rounding agree.
TEST(FilmsAgreeTest, PassesRounding) {
  const std::array cpu = {0.25F, 0.5F, 0.75F, 10.0F, 20.0F, 30.0F};
  const std::array gpu = {0.2501F, 0.4999F, 0.75F, 10.005F, 19.99F, 30.0F};
  EXPECT_TRUE(FilmsAgree(cpu, gpu, 3, {.tolerance = 1e-3F}));
}

// Below 1 the tolerance is absolute, above it relative: 0.002 from 0.1 is
// too far, 0.02 from 100 is not.
TEST(FilmsAgreeTest, ScalesTheToleranceAboveOne) {
  EXPECT_FALSE(FilmsAgree(std::array{0.1F}, std::array{0.102F}, 1,
                          {.tolerance = 1e-3F}));
  EXPECT_TRUE(FilmsAgree(std::array{100.0F}, std::array{100.02F}, 1,
                         {.tolerance = 1e-3F}));
}

// A miss's depth agrees only with a miss's.
TEST(FilmsAgreeTest, ComparesInfinitiesExactly) {
  EXPECT_TRUE(FilmsAgree(std::array{kInfinity}, std::array{kInfinity}, 1,
                         {.tolerance = 1e-3F}));
  EXPECT_FALSE(FilmsAgree(std::array{kInfinity}, std::array{1000.0F}, 1,
                          {.tolerance = 1e-3F}));
}

// Two edge pixels of four differ: they pass when two are allowed, and fail
// when one is.
TEST(FilmsAgreeTest, AllowsTheStatedMismatches) {
  const std::array cpu = {1.0F, 2.0F, 3.0F, 4.0F};
  const std::array gpu = {1.0F, 5.0F, 3.0F, 0.0F};
  EXPECT_TRUE(
      FilmsAgree(cpu, gpu, 1, {.tolerance = 1e-3F, .most_mismatches = 2}));
  EXPECT_FALSE(
      FilmsAgree(cpu, gpu, 1, {.tolerance = 1e-3F, .most_mismatches = 1}));
}

// A pixel differs when any one of its channels does.
TEST(FilmsAgreeTest, ComparesEveryChannel) {
  EXPECT_FALSE(FilmsAgree(std::array{0.5F, 0.5F, 0.5F},
                          std::array{0.5F, 0.5F, 0.6F}, 3,
                          {.tolerance = 1e-3F}));
}

// Films of different sizes are not compared.
TEST(FilmsAgreeTest, FailsFilmsOfDifferentSizes) {
  EXPECT_FALSE(FilmsAgree(std::array{0.5F, 0.5F}, std::array{0.5F}, 1,
                          {.tolerance = 1e-3F}));
}

}  // namespace
}  // namespace umbra::integrator::testing
