// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The paths that one thread of a CPU device carries through the wavefront
// stages of a render, and where they lie in memory
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// Why wavefront stages. The simple way to render is to follow one path to
// its end, then the next. Each path then runs every piece of code in turn:
// the camera, the BVH, the materials, the lights. A core keeps the code and
// the data it used last in small, fast caches. Each piece of code pushes the
// others out. So a thread takes about a thousand paths at once. It runs one
// piece of code, a wavefront stage, over all of them before the next stage.
//
// The wavefront stages, and what each reads and writes:
//
//   stage        reads                          writes
//   1 camera     camera, sampler's cache        sampler, ray, wavelengths;
//                                               paths going on
//   2 intersect  paths going on, ray, BVHs      hits; first surfaces of
//                                               the camera rays
//   3 shade      hits, throughput, scattering,  light of lights met; shadow
//                emitters, materials            rays; next ray, throughput,
//                                               scattering and sampler;
//                                               paths going on
//   4 shadow     shadow rays, BVHs              light of the rays not blocked
//   5 gather     light, wavelengths, first      pixel sums; samples
//                surfaces                       dropped
//
// Stage 2 traces the camera rays in packets, and the rays after a bounce one
// by one (src/device/cpu/trace.h).
//
// Stages 2 to 4 run once per bounce, until no path goes on. A path ends
// when it meets nothing, or meets a light. A path ends too when Russian
// roulette ends it (include/umbra/render/backend/integrator/path_throughput.h).
// A path that ends keeps its slot, with its light, until stage 5. The next wave
// starts every slot anew.
//
// A path that meets nothing leaves no hit. A hit that no light reaches
// leaves no shadow ray. So the hits and the shadow rays are path queues:
// lists without gaps, each entry naming its path. The paths that go on are
// a path queue too, kept in the hits' list of paths. That works for two
// reasons:
//
// - A path that goes on met something, so it has an entry among the hits.
// - Each wavefront stage writes an entry no later than the one it reads.
//
// The layout. Each quantity is an array over the paths. A wavefront stage
// reads only the arrays it needs, one after another. A cache loads memory
// best in that order. This layout is a structure of arrays.
//
// The size. The buffer must fit in the core's second cache, the L2, beside
// the BVH nodes that the rays visit. An L2 holds 512 KiB on the smallest
// processors umbra is built for. So the buffer takes at most 288 KiB of it,
// a little over half: 9/16. That leaves the BVH nodes 224 KiB. It holds
// kPathsPerWave paths of about 280 bytes each. A path keeps its first
// surface to the end, so that its sample is judged whole
// (include/umbra/render/backend/integrator/pixel_sums.h).
//
// A thread renders a block of pixels at a time, at most kPixelsPerBlock of
// them. A wave is one filling of the buffer: every pixel of the block, over
// as many passes as fit. A block of 16 × 16 pixels takes 4 passes a wave.
//
// A device allocates one buffer per thread of its arena as a product
// starts. So no batch allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). No path crosses from
// one thread to another.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The paths a buffer holds.
inline constexpr std::uint32_t kPathsPerWave = 1024;

// The most pixels a thread renders at once: those of a tile of kTileSize.
// A thread renders a larger tile one block after another.
inline constexpr std::uint32_t kPixelsPerBlock = 256;

// The most bytes a buffer takes: a little over half of the smallest L2.
inline constexpr std::size_t kMostPathBytes =
    (288U * base::quantity::kKiB).Value();

// The number of a path in its wave, below kPathsPerWave.
using PathNumber = std::uint16_t;

// A list, without gaps, of what some paths of a wave hold for the next
// wavefront stage.
template <typename Entry>
struct PathQueue {
  // The entries in use, from the first.
  std::uint32_t size = 0;
  // The path of each entry.
  std::array<PathNumber, kPathsPerWave> paths{};
  // What each entry holds.
  std::array<Entry, kPathsPerWave> entries{};
};

// The light that reaches the camera through a surface, if its shadow ray
// meets nothing.
struct PendingLight {
  // The ray from the surface to the light.
  render::backend::integrator::ShadowRay ray;
  // The light, at the wavelengths of the path.
  render::backend::spectrum::SampledSpectrum light;
};

// The paths of one thread (see the file's description).
struct PathBuffer {
  // The sampler of each path.
  std::array<render::backend::sampler::Sampler, kPathsPerWave> samplers{};
  // The ray each path follows: from the camera, or from the path's last
  // vertex.
  std::array<Ray, kPathsPerWave> rays{};
  // The wavelengths each path carries.
  std::array<render::backend::spectrum::PathWavelengths, kPathsPerWave>
      wavelengths{};
  // The light each path has gathered.
  std::array<render::backend::spectrum::SampledSpectrum, kPathsPerWave> light{};
  // What each path's camera ray met first, which stage 5 sums with the
  // path's light. A path's sample is judged whole there, so stage 2 keeps it
  // until then.
  std::array<render::backend::integrator::FirstSurface, kPathsPerWave> first{};
  // What each path carries to the end of its ray, β.
  std::array<render::backend::spectrum::SampledSpectrum, kPathsPerWave>
      throughputs{};
  // How each path's ray was drawn, for the light the ray may meet. The
  // path's ratios follow from it (render::backend::integrator::RatiosAfter).
  std::array<render::backend::integrator::Scattering, kPathsPerWave>
      scatterings{};
  // What the rays met. From stage 3 to the next bounce's stage 2, the
  // queue's paths are those that go on. Stage 2 puts what each meets in
  // their place.
  PathQueue<Hit> hits;
  // The light that waits for a shadow ray.
  PathQueue<PendingLight> pending;
  // The sums of each pixel of the block, over the batch.
  std::array<render::backend::integrator::PixelSums, kPixelsPerBlock> sums{};
  // The samples the thread dropped as not finite since the device last
  // read the count. Each thread counts its own, so no count is shared.
  std::uint64_t dropped = 0;
  // The rays the thread traced since the device last read the counts, by
  // kind. Each stage adds the rays of its queue at once.
  contract::pass::RayCounts traced;
};

static_assert(sizeof(PathBuffer) <= kMostPathBytes,
              "a thread's paths stay in its core's L2");

// The item of `items` at `position`. The position is below the number of
// items.
template <typename T, std::size_t kSize>
[[nodiscard]] inline T& At(std::array<T, kSize>& items UMBRA_LIFETIMEBOUND,
                           std::size_t position) [[clang::nonblocking]] {
  return std::span<T>(items).subspan(position, 1).front();
}

// The item of `items` at `position`, to read. The position is below the
// number of items.
template <typename T, std::size_t kSize>
[[nodiscard]] inline const T& At(
    const std::array<T, kSize>& items UMBRA_LIFETIMEBOUND, std::size_t position)
    [[clang::nonblocking]] {
  return std::span<const T>(items).subspan(position, 1).front();
}

// Adds `entry`, of the path `path`, to the end of `queue`. A path queue has
// room for every path of a wave, and a path adds at most one entry.
template <typename Entry>
inline void Push(PathQueue<Entry>& queue, std::uint32_t path,
                 const Entry& entry) [[clang::nonblocking]] {
  At(queue.paths, queue.size) = static_cast<PathNumber>(path);
  At(queue.entries, queue.size) = entry;
  ++queue.size;
}

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
