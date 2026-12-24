// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a GPU splits a batch's samples into waves of paths (WaveSamples
// in src/device/gpu/backend/paths.h). A GPU holds a fixed number of paths,
// whatever the size of the image. So a batch of any size has to be cut into
// pieces that fit, and each sample has to be in one piece and no more.
//
// Stage 7 of a wave adds up each pixel's samples in one thread. So every pixel
// of a wave has to be there the same number of times. That gives whole passes
// when a pass fits the paths, and otherwise a part of one pass.

#include "paths.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace umbra::device::gpu::backend {
namespace {

// The samples of each wave of a batch of `passes` passes over `pixels`
// pixels, in order.
std::vector<std::uint32_t> WavesOf(std::uint64_t pixels, std::uint64_t passes) {
  const std::uint64_t total = pixels * passes;
  std::vector<std::uint32_t> waves;
  for (std::uint64_t first = 0; first < total; first += waves.back()) {
    waves.push_back(WaveSamples(first, pixels, total));
  }
  return waves;
}

// A batch that fits the paths runs in one wave.
TEST(WaveSamplesTest, RunsASmallBatchInOneWave) {
  EXPECT_EQ(WavesOf(1000, 10), (std::vector<std::uint32_t>{10000}));
}

// A batch of many small passes runs in waves of as many whole passes as fit
// the paths. The last wave holds the passes left.
TEST(WaveSamplesTest, FillsAWaveWithWholePasses) {
  // 2²⁰ paths hold 1048 passes of 1000 pixels.
  EXPECT_EQ(WavesOf(1000, 2000), (std::vector<std::uint32_t>{1048000, 952000}));
}

// A pass of more pixels than the paths splits over waves, which end with
// the pass. So no wave holds a pixel twice.
TEST(WaveSamplesTest, SplitsAPassLargerThanThePaths) {
  constexpr std::uint64_t kPixels = std::uint64_t{kPathCapacity} + 5;
  EXPECT_EQ(WavesOf(kPixels, 2),
            (std::vector<std::uint32_t>{kPathCapacity, 5, kPathCapacity, 5}));
}

}  // namespace
}  // namespace umbra::device::gpu::backend
