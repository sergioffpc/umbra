// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that the CPU and the GPU render the same image: the films two
// devices render of one scene agree, pixel by pixel, within a stated
// tolerance.
//
// Why it holds. The rendering code is single-source
// (docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md):
// clang compiles it into the CPU devices and nvcc into the GPU's kernels,
// and both draw each sample from the same sampler, seeded by the pixel,
// the pass and the frame (include/umbra/sampling/sampler.h), so each sample's
// camera ray, and each path, is the same on both. What differs is each device's
// own part, its trace of a ray (Embree on a CPU, OptiX on a GPU), its compilers
// and their float arithmetic. So the films agree, but for the rounding of
// float32 in two implementations, and for the pixels some of whose samples
// graze an edge, which the two ray tracers may split between two triangles,
// or between a hit and a miss, differently. A mistake in either device's
// part, or in single-source code that one compiler takes differently, shows
// as a region of pixels that differ, not as scattered edge pixels.
//
// The tolerance. A value agrees when it differs by at most the relative
// tolerance times the larger of 1 and the CPU's value, so that values
// below 1 are compared absolutely; infinite values, the depth of a miss,
// agree only with the same infinity. A pixel agrees when all its channels
// do, and the films agree when at most the stated number of pixels does
// not.

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <span>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// The relative difference of float32 rounding in two implementations of
// the same arithmetic, which Agreement allows by default.
inline constexpr float kRoundingAgreement = 1e-3F;

// How closely two devices' films must agree.
struct Agreement {
  // The relative difference a value may take: of the order of float32's
  // rounding in two different implementations.
  float tolerance = kRoundingAgreement;
  // The most pixels that may differ by more: those on edges.
  std::size_t most_mismatches = 0;
};

// The share of a film's pixels that may graze an edge, where the two ray
// tracers may split a sample between two triangles, or between a hit and a
// miss, differently: one pixel in 200, half a percent, which a scene of
// a few large objects keeps well under.
inline constexpr std::size_t kPixelsPerEdgeMismatch = 200;

// The agreement of two renders of `pixels` pixels of a scene whose edges
// cross the image: kRoundingAgreement, and a share of
// 1 / kPixelsPerEdgeMismatch of the pixels on edges.
[[nodiscard]] constexpr Agreement EdgeAgreement(std::size_t pixels) {
  return {
      .tolerance = kRoundingAgreement,
      .most_mismatches = pixels / kPixelsPerEdgeMismatch,
  };
}

// Whether the films `cpu` and `gpu`, of `channels` channels each, agree
// within `agreement`. A failure says how many pixels differ and the first
// of them.
[[nodiscard]] ::testing::AssertionResult FilmsAgree(std::span<const float> cpu,
                                                    std::span<const float> gpu,
                                                    std::size_t channels,
                                                    const Agreement& agreement);

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
