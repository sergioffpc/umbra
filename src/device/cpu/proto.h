// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Prototype of issue 1406, never to be merged: waves of any size, sorted rays
// and hits, and the texture tiles that the hits read.

#pragma once

#include <x86intrin.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"

namespace umbra::device::cpu::internal {
struct RenderState;
struct PathBuffer;
}  // namespace umbra::device::cpu::internal

namespace umbra::device::cpu::internal::proto {

// One way to render.
struct Config {
  std::uint32_t tile = 16;         // pixels across an image tile
  std::uint32_t wave_passes = 4;   // passes in a wave
  std::uint32_t batch_passes = 4;  // passes in a batch
  std::uint32_t passes = 16;       // passes in all
  bool sort_rays = false;
  bool sort_hits = false;
  bool record = false;  // record the hits' texture tiles, or time the stages
  bool device_wave = false;  // design C: one wave after another
  float spread = 0.1F;       // the cone's angle after a bounce, in radians
  // How the threads go over the image, when `stops` is not empty. Each sweep
  // ends at a stop, and an image tile takes all the passes of the sweep.
  std::vector<std::uint32_t> stops;
  std::string order;  // tbb, rows or hilbert
  std::string plan;   // the stops as the configuration names them

  std::uint32_t WavePaths() const {
    return tile * tile * std::min(wave_passes, batch_passes);
  }
};

inline Config config;

// The ticks of the time-stamp counter that a thread spends, by stage.
struct Ticks {
  std::uint64_t camera = 0;
  std::uint64_t bounce = 0;
  std::uint64_t shadow = 0;
  std::uint64_t sort_bounce = 0;
  std::uint64_t sort_shadow = 0;
  std::uint64_t sort_hits = 0;
  std::uint64_t shade = 0;
  std::uint64_t total = 0;
  // Within Embree alone.
  std::uint64_t embree_bounce = 0;
  std::uint64_t embree_shadow = 0;
};

inline constinit thread_local std::uint64_t embree_ticks = 0;

inline std::uint64_t Now() { return __rdtsc(); }

// The hits a thread shades in one step, in order.
struct Step {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  std::uint64_t first = 0;  // position in the thread's requests
  std::uint32_t count = 0;
  std::uint32_t wave = 0;  // the wave's number in the render
  std::uint32_t bounce = 0;
  std::uint32_t image_tile = 0;
};

inline constexpr std::uint32_t kNoTile = ~0U;

struct Log {
  std::vector<std::uint32_t> requests;
  std::vector<Step> steps;
  std::uint64_t hits = 0;        // prototypes' surfaces shaded
  std::uint64_t untextured = 0;  // with no texture
  std::uint64_t constant = 0;    // a texture whose face is one color
  std::uint64_t unmapped = 0;    // no such face, or no (u, v)
  std::array<std::uint64_t, 16> by_bounce{};
  std::vector<std::uint64_t> bare;  // the hits of each material with no file
};

struct Keyed {
  std::uint64_t key;
  std::uint32_t value;
};

// Sorts by key, stable: a radix sort, whose digits that are all equal cost only
// the count.
inline void Sort(std::vector<Keyed>& items, std::vector<Keyed>& spare) {
  const std::size_t size = items.size();
  if (size < 256) {
    std::ranges::stable_sort(items, {}, &Keyed::key);
    return;
  }
  spare.resize(size);
  constexpr unsigned kBits = 11;
  constexpr std::size_t kBuckets = 1U << kBits;
  thread_local std::array<std::array<std::uint32_t, kBuckets>, 6> counts;
  for (auto& count : counts) {
    count.fill(0);
  }
  for (const Keyed& item : items) {
    for (unsigned digit = 0; digit < 6; ++digit) {
      ++counts[digit][(item.key >> (digit * kBits)) & (kBuckets - 1)];
    }
  }
  for (unsigned digit = 0; digit < 6; ++digit) {
    auto& count = counts[digit];
    const unsigned shift = digit * kBits;
    if (count[(items[0].key >> shift) & (kBuckets - 1)] == size) {
      continue;
    }
    std::uint32_t sum = 0;
    for (std::uint32_t& bucket : count) {
      const std::uint32_t here = bucket;
      bucket = sum;
      sum += here;
    }
    for (const Keyed& item : items) {
      spare[count[(item.key >> shift) & (kBuckets - 1)]++] = item;
    }
    std::swap(items, spare);
  }
}

// The box of the scene, which quantizes the rays' origins.
struct Bounds {
  std::array<float, 3> low{};
  std::array<float, 3> scale{};
};
inline Bounds bounds;

inline std::uint64_t Spread3(std::uint64_t bits) {
  bits &= 0x1fffff;
  bits = (bits | bits << 32) & 0x1f00000000ffff;
  bits = (bits | bits << 16) & 0x1f0000ff0000ff;
  bits = (bits | bits << 8) & 0x100f00f00f00f00f;
  bits = (bits | bits << 4) & 0x10c30c30c30c30c3;
  bits = (bits | bits << 2) & 0x1249249249249249;
  return bits;
}

// The ray key: the octant of the direction, then a Morton code of the origin.
inline std::uint64_t RayKey(
    const base::math::Pointf<base::math::World>& origin,
    const base::math::Vectorf<base::math::World>& direction) {
  const auto cell = [](float value, float low, float scale) {
    return static_cast<std::uint64_t>(
        std::clamp((value - low) * scale, 0.0F, 1048575.0F));
  };
  const std::uint64_t morton =
      Spread3(cell(origin.x(), bounds.low[0], bounds.scale[0])) |
      Spread3(cell(origin.y(), bounds.low[1], bounds.scale[1])) << 1 |
      Spread3(cell(origin.z(), bounds.low[2], bounds.scale[2])) << 2;
  const std::uint64_t octant = (direction.x() < 0 ? 1U : 0U) |
                               (direction.y() < 0 ? 2U : 0U) |
                               (direction.z() < 0 ? 4U : 0U);
  return octant << 60 | morton;
}

// Reads UMBRA_PROTO, a file with one Config per line, and runs each. Ends the
// process.
[[noreturn]] void Run(RenderState& state);

}  // namespace umbra::device::cpu::internal::proto

#pragma clang diagnostic pop
