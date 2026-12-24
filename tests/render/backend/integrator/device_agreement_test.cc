// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the comparison of two device films (see device_agreement.h). The
// films are written by hand here, so the tests need no GPU. They check that:
//
// - a difference as small as rounding passes;
// - the tolerance is a fixed amount below 1, and grows with the value above 1;
// - an infinite depth agrees only with the same infinity;
// - as many pixels as stated may differ, and one more fails;
// - the light compares by its own size, even below 1. It allows the stated
//   number of pixels whose paths went another way, and fails when the mean has
//   moved.

#include "device_agreement.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>

namespace umbra::render::backend::integrator::testing {
namespace {

constexpr float kInfinity = std::numeric_limits<float>::infinity();

// Films that differ only by rounding agree. The case is two RGB films of
// two pixels, apart by at most 0.01 in 20.
TEST(FilmsAgreeTest, PassesRounding) {
  const std::array cpu = {0.25F, 0.5F, 0.75F, 10.0F, 20.0F, 30.0F};
  const std::array gpu = {0.2501F, 0.4999F, 0.75F, 10.005F, 19.99F, 30.0F};
  EXPECT_TRUE(FilmsAgree(cpu, gpu, 3, {.tolerance = 1e-3F}));
}

// The tolerance is absolute below 1 and relative above 1. With a
// tolerance of 0.001, 0.002 from 0.1 is too far, and 0.02 from 100 is not.
TEST(FilmsAgreeTest, ScalesTheToleranceAboveOne) {
  EXPECT_FALSE(FilmsAgree(std::array{0.1F}, std::array{0.102F}, 1,
                          {.tolerance = 1e-3F}));
  EXPECT_TRUE(FilmsAgree(std::array{100.0F}, std::array{100.02F}, 1,
                         {.tolerance = 1e-3F}));
}

// An infinite depth agrees only with an infinite depth. A ray that misses
// has an infinite depth, and 1000 does not match it.
TEST(FilmsAgreeTest, ComparesInfinitiesExactly) {
  EXPECT_TRUE(FilmsAgree(std::array{kInfinity}, std::array{kInfinity}, 1,
                         {.tolerance = 1e-3F}));
  EXPECT_FALSE(FilmsAgree(std::array{kInfinity}, std::array{1000.0F}, 1,
                          {.tolerance = 1e-3F}));
}

// The comparison allows the stated number of mismatched pixels. Two pixels
// of four differ. The films pass when two mismatches are allowed, and fail
// when one is.
TEST(FilmsAgreeTest, AllowsTheStatedMismatches) {
  const std::array cpu = {1.0F, 2.0F, 3.0F, 4.0F};
  const std::array gpu = {1.0F, 5.0F, 3.0F, 0.0F};
  EXPECT_TRUE(
      FilmsAgree(cpu, gpu, 1, {.tolerance = 1e-3F, .most_mismatches = 2}));
  EXPECT_FALSE(
      FilmsAgree(cpu, gpu, 1, {.tolerance = 1e-3F, .most_mismatches = 1}));
}

// A pixel differs when any one of its channels differs. The case is one RGB
// pixel whose blue channel is 0.1 apart.
TEST(FilmsAgreeTest, ComparesEveryChannel) {
  EXPECT_FALSE(FilmsAgree(std::array{0.5F, 0.5F, 0.5F},
                          std::array{0.5F, 0.5F, 0.6F}, 3,
                          {.tolerance = 1e-3F}));
}

// Films of different sizes do not agree. The comparison fails without
// comparing a pixel.
TEST(FilmsAgreeTest, FailsFilmsOfDifferentSizes) {
  EXPECT_FALSE(FilmsAgree(std::array{0.5F, 0.5F}, std::array{0.5F}, 1,
                          {.tolerance = 1e-3F}));
}

// The light compares relatively to each pixel's own value, so a dim pixel
// is held to rounding too. 0.0011 is too far from 0.001 at a tolerance of
// 0.01, and 0.001001 is not.
TEST(LightAgreesTest, ComparesRelatively) {
  const LightAgreement agreement{.tolerance = 1e-2F, .mean_tolerance = 0.5F};
  EXPECT_TRUE(
      LightAgrees(std::array{0.001F}, std::array{0.001001F}, 1, agreement));
  EXPECT_FALSE(
      LightAgrees(std::array{0.001F}, std::array{0.0011F}, 1, agreement));
}

// A pixel whose path went another way may differ by any amount, up to the
// stated number of pixels. One pixel of four differs. The films pass when
// one such pixel is allowed, and fail when none is.
TEST(LightAgreesTest, AllowsTheStatedDivergedPixels) {
  const std::array cpu = {1.0F, 2.0F, 3.0F, 4.0F};
  const std::array gpu = {1.0F, 2.0F, 3.2F, 4.0F};
  EXPECT_TRUE(LightAgrees(
      cpu, gpu, 1,
      {.tolerance = 1e-3F, .most_diverged = 1, .mean_tolerance = 0.02F}));
  EXPECT_FALSE(LightAgrees(
      cpu, gpu, 1,
      {.tolerance = 1e-3F, .most_diverged = 0, .mean_tolerance = 0.02F}));
}

// The mean of each channel holds the films together where few pixels
// differ. The one pixel allowed to differ moves the mean of the second
// channel by a third, more than the 2% allowed.
TEST(LightAgreesTest, FailsAMeanThatMoved) {
  const std::array cpu = {1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
  const std::array gpu = {1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 2.0F};
  EXPECT_FALSE(LightAgrees(
      cpu, gpu, 2,
      {.tolerance = 1e-3F, .most_diverged = 1, .mean_tolerance = 0.02F}));
}

}  // namespace
}  // namespace umbra::render::backend::integrator::testing
