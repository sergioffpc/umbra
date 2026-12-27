// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The paths that one thread of a CPU device carries at once, and how they lie
// in memory
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). This
// file owns the wavefront path tracer, its wavefront stages, and the structure
// of arrays.
//
// A path is a chain of rays. It starts at the camera, and goes from surface to
// surface toward the lights. Each sample of a pixel is one path
// (src/render/backend/integrator/README.md). At each surface, a path needs
// different code and different data: the trees of boxes to find the surface,
// then the materials and the lights, then the trees again for the shadow ray.
//
// The problem. A core is fast only while what it needs lies in its caches, the
// small memories beside it (include/umbra/base/machine/cpu_topology.h). Suppose
// that a thread follows one path to its end, then the next. Each step loads its
// code and its data into the caches, and pushes out those of the step before. A
// moment later, the thread needs them again.
//
// The solution. A thread takes about a thousand paths at once. It runs one step
// over all of them, and only then the next step. Such a step is a wavefront
// stage, and the paths go forward together, as one wave. With four paths, where
// path 2 meets nothing:
//
//   one path after another         one wavefront stage after another
//
//   camera     path 0              camera     paths 0 1 2 3
//   intersect  path 0              intersect  paths 0 1 2 3
//   shade      path 0              shade      paths 0 1   3
//   shadow     path 0              shadow     paths 0 1   3
//   intersect  path 0              intersect  paths 0 1   3
//   …                              …
//   camera     path 1
//   …
//
// On the right, the code and the data of a stage are loaded once, and serve all
// the paths. A path tracer built so is a wavefront path tracer.
//
// The wavefront stages, and what each reads and writes:
//
//   stage        reads                          writes
//   1 camera     camera, sampler's cache        sampler, ray, wavelengths;
//                                               paths going on
//   2 intersect  paths going on, ray, BVHs      hits; first surfaces of
//                                               the camera rays; light of
//                                               the rays that meet nothing
//   3 shade      hits, throughput, scattering,  light of lights met; shadow
//                emitters, materials            rays; next ray, throughput,
//                                               scattering and sampler;
//                                               paths going on
//   4 shadow     shadow rays, BVHs              light of the rays not blocked
//   5 gather     light, wavelengths, first      pixel sums; samples
//                surfaces                       dropped
//
// Stages 2 to 4 run once per bounce, until no path goes on. Stage 2 traces the
// camera rays in packets, and the rays after a bounce one by one
// (src/device/cpu/trace.h). A path ends in one of these ways:
//
// - its ray meets a light, or nothing;
// - its surface sends it in no direction;
// - Russian roulette ends it, a random choice that ends paths with little light
//   left (include/umbra/render/backend/integrator/path_throughput.h).
//
// A path that ends keeps its place in the arrays, with the light that it found,
// until stage 5. The next wave starts every place anew.
//
// Path queues. Fewer paths go on after each bounce. To look at all thousand
// places for the few that still go on would waste time. So each stage leaves a
// list of the paths that the next one has to visit, a path queue. Each entry
// holds the number of its path, and there are no gaps. There are two: the hits,
// and the light that waits for a shadow ray.
//
// The paths that go on have no queue of their own. They are listed in the hits'
// list of paths. For example, paths 0 to 5 go on, path 2 meets nothing, and
// path 3 meets a light:
//
//   paths going on     0 1 2 3 4 5
//   2 intersect        0 1 3 4 5       the hits: path 2 has left
//   3 shade            0 1 4 5         the paths going on: path 3 has ended
//
// One list is enough because each stage reads an entry before it writes over
// it. A stage writes at most one entry for each that it reads, so it never
// writes past the entry that it is reading.
//
// The layout. A path has a ray, a sampler, wavelengths, light and so on. The
// buffer does not keep the things of one path side by side. It keeps each
// quantity in an array of its own, over all the paths. That is a structure of
// arrays:
//
//   one record per path     │ray 0│light 0│…│ray 1│light 1│…│ray 2│…
//   structure of arrays     │ray 0│ray 1│ray 2│…  │light 0│light 1│…
//
// A wavefront stage needs a few quantities of every path. Here it reads only
// their arrays, from one end to the other. A core loads memory in small blocks,
// and guesses that the next block follows the last. So both work in its favor:
// no block holds what the stage does not need, and the next one is on its way
// before the stage asks for it.
//
// The size. The buffer has to fit in the core's second cache, the L2, and leave
// room for the boxes that the rays visit. The smallest processors that umbra is
// built for have an L2 of 512 KiB. So the buffer takes at most 288 KiB, which
// leaves 224 KiB. That is room for kPathsPerWave paths, 1024, of about 280
// bytes each. A static_assert below holds the buffer to its size.
//
// Blocks and waves. A thread renders a block of pixels at a time, at most
// kPixelsPerBlock of them, 256. A wave is one filling of the buffer: every
// pixel of the block, over as many sample passes as fit. A block of 16 × 16
// pixels has 256 paths per pass, so a wave holds 4 passes.
//
// Each thread of the device's arena has one buffer, and no path goes from one
// thread to another. The device allocates the buffers as its first product
// starts, and never while it renders a batch
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <vector>

#include "proto.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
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
inline std::uint32_t kPathsPerWave = 1024;

// Prototype: an array of a wave, of the size that the run chooses.
template <typename T>
struct Column {
  std::vector<T> items;
  // NOLINTNEXTLINE
  operator std::span<T>() { return items; }
  // NOLINTNEXTLINE
  operator std::span<const T>() const { return items; }
};

// The most pixels a thread renders at once: those of an image tile of
// kImageTileSize. A thread renders a larger image tile one block after another.
inline std::uint32_t kPixelsPerBlock = 256;

// The most bytes a buffer takes: a little over half of the smallest L2.
inline constexpr std::size_t kMostPathBytes =
    (288U * base::quantity::kKiB).Value();

// The number of a path in its wave, below kPathsPerWave.
using PathNumber = std::uint32_t;

// A list, without gaps, of what some paths of a wave hold for the next
// wavefront stage.
template <typename Entry>
struct PathQueue {
  // The entries in use, from the first.
  std::uint32_t size = 0;
  // The path of each entry.
  Column<PathNumber> paths;
  // What each entry holds.
  Column<Entry> entries;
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
  Column<render::backend::sampler::Sampler> samplers;
  // The ray each path follows: from the camera, or from the path's last
  // vertex.
  Column<Ray> rays;
  // The wavelengths each path carries.
  Column<render::backend::spectrum::PathWavelengths> wavelengths;
  // The light each path has gathered.
  Column<render::backend::spectrum::SampledSpectrum> light;
  // What each path's camera ray met first, which stage 5 sums with the
  // path's light. A path's sample is judged whole there, so stage 2 keeps it
  // until then.
  Column<render::backend::integrator::FirstSurface> first;
  // The path throughput β of each path: the share of a light found next that
  // reaches the camera
  // (include/umbra/render/backend/integrator/path_throughput.h).
  Column<render::backend::spectrum::SampledSpectrum> throughputs;
  // How each path's ray was drawn, for the light the ray may meet. The
  // path's ratios follow from it (render::backend::integrator::RatiosAfter).
  Column<render::backend::integrator::Scattering> scatterings;
  // What the rays met. From stage 3 to the next bounce's stage 2, the
  // queue's paths are those that go on. Stage 2 puts what each meets in
  // their place.
  PathQueue<Hit> hits;
  // The light that waits for a shadow ray.
  PathQueue<PendingLight> pending;
  // The sums of each pixel of the block, over the batch.
  Column<render::backend::integrator::PixelSums> sums;
  // The samples the thread dropped as not finite since the device last
  // read the count. Each thread counts its own, so no count is shared.
  std::uint64_t dropped = 0;
  // The rays the thread traced since the device last read the counts, by
  // kind. Each stage adds the rays of its queue at once.
  contract::pass::RayCounts traced;

  // Prototype.
  std::uint32_t capacity = 0;
  std::uint32_t pixels = 0;
  std::uint32_t wave = 0;
  std::uint32_t image_tile = 0;
  std::uint32_t bounce = 0;
  contract::film::PassBatch passes{};
  // The paths that go on, while the hits are read in another order.
  Column<PathNumber> going;
  // The width of each path's cone at its last vertex, and its angle.
  Column<float> width;
  Column<float> spread;
  std::vector<proto::Keyed> keys;
  std::vector<proto::Keyed> spare;
  proto::Ticks ticks;
  proto::Log log;

  // Makes room for the waves of the run's Config.
  void Fit() {
    if (capacity == kPathsPerWave && pixels == kPixelsPerBlock) {
      return;
    }
    capacity = kPathsPerWave;
    pixels = kPixelsPerBlock;
    const auto fit = [](auto& column, std::uint32_t size) {
      std::remove_reference_t<decltype(column.items)>().swap(column.items);
      column.items.resize(size);
    };
    fit(samplers, capacity);
    fit(rays, capacity);
    fit(wavelengths, capacity);
    fit(light, capacity);
    fit(first, capacity);
    fit(throughputs, capacity);
    fit(scatterings, capacity);
    fit(hits.paths, capacity);
    fit(hits.entries, capacity);
    fit(pending.paths, capacity);
    fit(pending.entries, capacity);
    fit(going, capacity);
    fit(width, capacity);
    fit(spread, capacity);
    fit(sums, pixels);
  }
};

// The item of `items` at `position`. The position is below the number of
// items.
template <typename T>
[[nodiscard]] inline T& At(Column<T>& items UMBRA_LIFETIMEBOUND,
                           std::size_t position) [[clang::nonblocking]] {
  return std::span<T>(items.items).subspan(position, 1).front();
}

// The item of `items` at `position`, to read. The position is below the
// number of items.
template <typename T>
[[nodiscard]] inline const T& At(const Column<T>& items UMBRA_LIFETIMEBOUND,
                                 std::size_t position) [[clang::nonblocking]] {
  return std::span<const T>(items.items).subspan(position, 1).front();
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
