// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that a CPU and a GPU render the same image. It compares the device
// films of the two, pixel by pixel, for one scene.
//
// Why the films agree. The rendering code is single-source: it is written once,
// and compiled for both kinds of device
// (docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md).
// Both draw each sample with the same random numbers, which follow from the
// pixel, the pass and the frame
// (include/umbra/render/backend/sampler/sampler.h). So sample s of a pixel
// follows the same path on both.
//
// Why they are not equal to the last digit. Each kind of device traces rays
// with a library of its own, Embree on a CPU and OptiX on a GPU, and has
// compilers of its own. So two things differ:
//
// - Rounding. The two add the same floats in another order, and the last digits
//   differ.
// - Edges. A ray that grazes the edge of an object may hit it on one device and
//   miss it on the other. The pixel then has one sample of another color.
//
// What a mistake looks like. A mistake may lie in the part that one device has
// of its own, or in single-source code that one compiler takes in another way.
// It shows as a whole region of pixels that differ, not as a few pixels
// scattered along edges. So the comparison allows a small number of pixels to
// differ, and no more.
//
// Comparing the values of a pixel (FilmsAgree). A value may differ by the
// tolerance times the CPU's value, or by the tolerance itself when the CPU's
// value is below 1. With a tolerance of 0.001, a value of 20 may differ by
// 0.02, and a value of 0.1 by 0.001. An infinite value, such as the depth of a
// ray that meets nothing, agrees only with the same infinity. A pixel agrees
// when all of its channels agree.
//
// Comparing the light (LightAgrees). The light of a pixel comes from paths that
// bounce many times, so they graze more edges than a camera ray does. A path
// that hits on one device and misses on the other goes another way from there.
// It gives its pixel another random sample of the same light. Such a pixel is
// not wrong, but it is far from equal. So the comparison allows more pixels to
// differ, and also compares the mean of each channel over the whole image. The
// mean moves little when a few samples change, and moves much when one device
// loses light.

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <span>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The difference that rounding may make between two devices, as a part of the
// value: a thousandth. Agreement allows it by default.
inline constexpr float kRoundingAgreement = 1e-3F;

// How closely two device films must agree.
struct Agreement {
  // How far apart two values may lie, as a part of the CPU's value or of 1,
  // whichever is larger.
  float tolerance = kRoundingAgreement;
  // The most pixels that may differ by more. These are the pixels on edges.
  std::size_t most_mismatches = 0;
};

// One pixel in this many may lie on an edge and differ: one in 200, half a
// percent. A scene of a few large objects keeps well under that share.
inline constexpr std::size_t kPixelsPerEdgeMismatch = 200;

// The agreement of two renders of `pixels` pixels, for a scene whose edges
// cross the image. The values agree to kRoundingAgreement. A share of
// 1 / kPixelsPerEdgeMismatch of the pixels may lie on edges and differ.
[[nodiscard]] constexpr Agreement EdgeAgreement(std::size_t pixels) {
  return {
      .tolerance = kRoundingAgreement,
      .most_mismatches = pixels / kPixelsPerEdgeMismatch,
  };
}

// How closely the light of two device films must agree.
struct LightAgreement {
  // How far apart two values may lie, as a part of the larger of the two.
  float tolerance = kRoundingAgreement;
  // The most pixels that may differ by more. These are the pixels whose paths
  // went another way.
  std::size_t most_diverged = 0;
  // How far apart the means of a channel over the image may lie, as a part of
  // the larger of the two.
  float mean_tolerance = 0.0F;
};

// One pixel in this many may have a path that goes another way on each device:
// one in 50, two percent.
inline constexpr std::size_t kPixelsPerDivergedPath = 50;

// How far apart the mean light of two images may lie, as a part of itself: two
// percent. A few pixels of other samples move it by far less.
inline constexpr float kMeanLightAgreement = 0.02F;

// The agreement of the light of two renders of `pixels` pixels.
[[nodiscard]] constexpr LightAgreement PathAgreement(std::size_t pixels) {
  return {
      .tolerance = kRoundingAgreement,
      .most_diverged = pixels / kPixelsPerDivergedPath,
      .mean_tolerance = kMeanLightAgreement,
  };
}

// Whether the light of the films `cpu` and `gpu` agrees within `agreement`.
// Each pixel has `channels` channels. A failure says how many pixels differ,
// or which channel's mean.
[[nodiscard]] ::testing::AssertionResult LightAgrees(
    std::span<const float> cpu, std::span<const float> gpu,
    std::size_t channels, const LightAgreement& agreement);

// Whether the films `cpu` and `gpu` agree within `agreement`. Each pixel
// has `channels` channels. A failure says how many pixels differ, and gives
// the first of them.
[[nodiscard]] ::testing::AssertionResult FilmsAgree(std::span<const float> cpu,
                                                    std::span<const float> gpu,
                                                    std::size_t channels,
                                                    const Agreement& agreement);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
