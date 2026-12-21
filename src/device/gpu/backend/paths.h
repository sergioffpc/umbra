// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The paths that a GPU device carries through the wavefront stages of a
// batch, and the queues between the stages
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// The host allocates them once, at the device's first render. Their size
// depends on neither the image nor the batch. The stages (wavefront.cu)
// read and write them. Both sides read this file, so it holds plain data,
// the same bytes to clang and to nvcc.
//
// Why a wavefront. A GPU runs thousands of threads at once, in warps of 32
// that execute one instruction together. It hides the time a thread waits
// for memory by running other warps meanwhile. It loses most when the
// threads of a warp take different branches, since the warp then runs each
// branch in turn. A path that runs every step of its own, from the camera
// to its end, branches its own way at each step. So the GPU keeps about a
// million paths in flight. It runs one step, a wavefront stage, over all the
// paths that need it, as one launch, then the next step (Laine, Karras and
// Aila, "Megakernels Considered Harmful: Wavefront Path Tracing on GPUs",
// HPG 2013).
//
// A batch's samples are numbered pass after pass: sample s is pixel s mod P
// of pass s div P, for P pixels. A wave takes the next samples that fit the
// paths (WaveSamples). Each wave runs these stages, each one launch:
//
//   stage        reads                          writes
//   1 wave       the batch's next sample        the wave's samples; the
//                                               queues emptied
//   2 camera     camera, sampler's cache        sampler, ray, wavelengths,
//                                               light, throughput; every
//                                               path going on
//   3 intersect  paths going on, their rays,    hits, and the hits' queue;
//                the IAS                        light of the rays that
//                                               leave; first surfaces
//   4 shade      hits, throughput, scattering,  light of lights met; pending
//                emitters, materials            light, and the shadow
//                                               queue; next ray, throughput,
//                                               scattering and sampler;
//                                               paths going on
//   5 shadow     shadow queue, pending light,   light of the rays nothing
//                the IAS                        blocks
//   6 finish     paths still going on           their light, to their end
//   7 gather     light, wavelengths, first      the device film
//                surfaces, the device film
//
// Stages 3 to 5 run once per bounce, kWavefrontBounces times. A path ends
// when its ray meets nothing or a light, or when Russian roulette ends it
// (include/umbra/render/backend/integrator/path_throughput.h). The host
// cannot know when the last path ends without waiting for the GPU. So it
// queues a fixed number of bounces. Stage 6 carries the few paths left to
// their end, each in one thread, with the functions of stages 3 to 5.
// Stage 7 folds each pixel's samples into the device film, one thread a
// pixel, so no two threads update a pixel at once. The stages count the
// rays they trace, by kind, into BatchTally. The host waits once, for
// the last wave's stage 7.
//
// The queues. A queue lists the paths a stage takes, without gaps, by their
// numbers in the wave. A stage adds to the next stage's queue through an
// atomic count. A stage's launch runs one thread per path of the wave. A
// thread past the end of its queue does nothing. The paths going on
// alternate between two queues, by the parity of the bounce. The first
// thread of a stage empties the queues that the stage neither reads nor
// writes, and that the next stage writes.
//
// Each path keeps its slot in the arrays for the whole wave, with its
// light, until stage 7 gathers it. Path i of a wave is the wave's sample
// first + i.

#pragma once

#include <array>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The paths a GPU device holds in flight: 2²⁰, about a million. A wave holds
// at most this many samples, whatever the image and the batch.
inline constexpr std::uint32_t kPathCapacity = 1U << 20U;

// The bounces that stages 3 to 5 run for each wave. Stage 6 carries the
// paths still going on after them to their end.
inline constexpr std::uint32_t kWavefrontBounces = 8;

// The samples of the wave that starts at sample `first` of a batch of
// `total` samples over `pixels` pixels. When a pass fits the paths, a wave
// holds whole passes, as many as fit. Otherwise it holds the pixels of one
// pass that fit, and ends with the pass. So a wave holds each pixel the
// same number of times, and stage 7 sums a pixel in one thread.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint32_t WaveSamples(
    std::uint64_t first, std::uint64_t pixels,
    std::uint64_t total) UMBRA_NONBLOCKING {
  const std::uint64_t left = total - first;
  if (pixels <= kPathCapacity) {
    const std::uint64_t whole = (kPathCapacity / pixels) * pixels;
    return static_cast<std::uint32_t>(left < whole ? left : whole);
  }
  const std::uint64_t in_pass = pixels - (first % pixels);
  const std::uint64_t most = in_pass < kPathCapacity ? in_pass : kPathCapacity;
  return static_cast<std::uint32_t>(left < most ? left : most);
}

// The ray a path follows: from the camera, or from the path's last vertex.
struct PathRay {
  // Where the ray starts.
  base::math::Pointf<base::math::World> origin;
  // Where it goes, of unit length.
  base::math::Directionf<base::math::World> direction;
  // When it is cast, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
  // The nearest and the farthest t at which it meets something.
  base::math::RayParameter<float> t_min{0.0F};
  base::math::RayParameter<float> t_max{__builtin_huge_valf()};
};

// What a path's ray meets.
enum class HitKind : std::uint8_t {
  // A triangle of a prototype's instance.
  kPrototype,
  // The shape of a light's instance.
  kLight,
};

// Where a path's ray meets a prototype or the shape of a light. A
// closest-hit program writes it.
struct PathHit {
  // A prototype or a light.
  HitKind kind = HitKind::kPrototype;
  // The side of a light's shape the ray meets. A prototype's is the front.
  render::backend::light::EmitterSide side =
      render::backend::light::EmitterSide::kFront;
  // The id of the prototype or of the light.
  std::uint32_t id = 0;
  // The triangle of a prototype, or the emitter of a light's instance, by
  // its index in the device's table of emitters.
  std::uint32_t element = 0;
  // The t of the hit along the ray.
  base::math::RayParameter<float> parameter{0.0F};
  // The geometric normal at the hit, facing the ray.
  base::math::Normalf<base::math::World> normal;
  // How large the numbers are that place the instance's surface.
  base::math::Reach reach;
};

// The light that reaches the camera through a surface, if its shadow ray
// meets nothing.
struct PendingLight {
  // The ray from the surface to the light.
  render::backend::integrator::ShadowRay ray;
  // The light, at the wavelengths of the path.
  render::backend::spectrum::SampledSpectrum light;
};

// What a batch counts as its waves run, for the host to read once the batch
// ends. The counts are raw, for threads add to them atomically. The host
// gives them their types as it reads them (render.cc).
struct BatchTally {
  // The samples the batch dropped as not finite.
  std::uint64_t dropped = 0;
  // The camera rays the batch traced: one per sample.
  std::uint64_t camera_rays = 0;
  // The rays the batch's paths went on along after a surface.
  std::uint64_t bounce_rays = 0;
  // The shadow rays the batch traced.
  std::uint64_t shadow_rays = 0;
};

// The counts that the stages share in the GPU's memory.
struct WaveControl {
  // The entries of each of the two queues of paths going on.
  std::array<std::uint32_t, 2> going{};
  // The entries of the hits' queue.
  std::uint32_t hits = 0;
  // The entries of the shadow queue.
  std::uint32_t shadows = 0;
  // The bounces the paths of the wave made before the stage that runs.
  std::uint32_t bounces = 0;
  // The samples of the wave.
  std::uint32_t samples = 0;
  // The first sample of the wave, among the batch's.
  std::uint64_t first = 0;
  // The first sample of the next wave.
  std::uint64_t next = 0;
  // What the batch counted. Stage 7's threads add the samples they drop
  // atomically. The first thread of stages 3 and 5 adds the rays of its
  // queue. Stage 6's threads add the rays they trace atomically.
  BatchTally tally;
};

// Where the paths and the queues lie in the GPU's memory, each array of
// kPathCapacity entries. The host fills it in once.
struct PathArrays {
  // The sampler of each path.
  render::backend::sampler::Sampler* UMBRA_NULLABLE samplers = nullptr;
  // The ray each path follows.
  PathRay* UMBRA_NULLABLE rays = nullptr;
  // The wavelengths each path carries.
  render::backend::spectrum::PathWavelengths* UMBRA_NULLABLE wavelengths =
      nullptr;
  // The light each path has gathered.
  render::backend::spectrum::SampledSpectrum* UMBRA_NULLABLE light = nullptr;
  // What each path's camera ray met first.
  render::backend::integrator::FirstSurface* UMBRA_NULLABLE first = nullptr;
  // What each path carries to the end of its ray, β.
  render::backend::spectrum::SampledSpectrum* UMBRA_NULLABLE throughputs =
      nullptr;
  // How each path's ray was drawn.
  render::backend::integrator::Scattering* UMBRA_NULLABLE scatterings = nullptr;
  // What each path's ray met.
  PathHit* UMBRA_NULLABLE hits = nullptr;
  // The light each path waits to add, once its shadow ray is traced.
  PendingLight* UMBRA_NULLABLE pending = nullptr;
  // The two queues of the paths going on, by the parity of the bounce.
  std::array<std::uint32_t* UMBRA_NULLABLE, 2> going{};
  // The queue of the paths whose ray met something.
  std::uint32_t* UMBRA_NULLABLE hit_queue = nullptr;
  // The queue of the paths that wait for a shadow ray.
  std::uint32_t* UMBRA_NULLABLE shadow_queue = nullptr;
  // The counts the stages share.
  WaveControl* UMBRA_NULLABLE control = nullptr;
};

// The bytes of one path, over every array and queue of PathArrays.
inline constexpr std::uint64_t kPathBytes =
    sizeof(render::backend::sampler::Sampler) + sizeof(PathRay) +
    sizeof(render::backend::spectrum::PathWavelengths) +
    sizeof(render::backend::spectrum::SampledSpectrum) +
    sizeof(render::backend::integrator::FirstSurface) +
    sizeof(render::backend::spectrum::SampledSpectrum) +
    sizeof(render::backend::integrator::Scattering) + sizeof(PathHit) +
    sizeof(PendingLight) + (4 * sizeof(std::uint32_t));

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
