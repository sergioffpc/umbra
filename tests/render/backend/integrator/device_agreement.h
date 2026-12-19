// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that the CPU and the GPU render the same image. The device films
// that two devices render of one scene agree pixel by pixel, within a
// stated tolerance.
//
// Why it holds. The rendering code is single-source
// (docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md).
// clang compiles it into the CPU devices, and nvcc into the GPU's kernels.
// Both draw each sample from the same sampler, seeded by the pixel, the
// pass and the frame (include/umbra/render/backend/sampler/sampler.h). So each
// sample's camera ray and path are the same on both.
//
// Each device's own part differs:
//
// - its trace of a ray: Embree on a CPU, OptiX on a GPU;
// - its compilers, and their float arithmetic.
//
// So the films agree, with two exceptions. The first is the rounding of
// float32 in two implementations. The second is a pixel with samples that
// graze an edge. The two ray tracers may split such a sample differently,
// between two triangles or between a hit and a miss.
//
// A mistake shows as a region of pixels that differ, not as scattered edge
// pixels. The mistake may lie in either device's own part. It may also lie
// in single-source code that one compiler takes differently.
//
// The tolerance. A value agrees when it differs by at most the relative
// tolerance times the larger of 1 and the CPU's value. So values below 1
// are compared absolutely. An infinite value, such as the depth of a miss,
// agrees only with the same infinity. A pixel agrees when all its channels
// agree. The films agree when at most the stated number of pixels
// disagree.
//
// The light. A path bounces many times, so it grazes more edges than a
// camera ray. A path that goes another way on one device gives its pixel
// another sample of the same light. Such a pixel differs by noise, not by
// rounding. So the light of two films agrees when most pixels agree to
// rounding, relative to their own value. The mean of each channel over the
// image must also agree within a share of itself.

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <span>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The relative difference that float32 rounding makes between two
// implementations of the same arithmetic. Agreement allows it by default.
inline constexpr float kRoundingAgreement = 1e-3F;

// How closely two device films must agree.
struct Agreement {
  // The relative difference a value may take. It is of the order of
  // float32's rounding in two different implementations.
  float tolerance = kRoundingAgreement;
  // The most pixels that may differ by more, which are the pixels on edges.
  std::size_t most_mismatches = 0;
};

// One over the share of a film's pixels that may graze an edge: one pixel
// in 200, half a percent. On those pixels the two ray tracers may split a
// sample differently. A scene of a few large objects keeps well under that
// share.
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
  // The relative difference a pixel's value may take, of its larger value.
  float tolerance = kRoundingAgreement;
  // The most pixels that may differ by more, whose paths went another way.
  std::size_t most_diverged = 0;
  // The relative difference the mean of a channel over the image may take.
  float mean_tolerance = 0.0F;
};

// One over the share of a film's pixels whose paths may go another way on
// each device: one pixel in 50, two percent.
inline constexpr std::size_t kPixelsPerDivergedPath = 50;

// The share of itself by which the mean light of an image may differ: two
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
