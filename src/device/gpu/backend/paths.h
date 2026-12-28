// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The paths that a GPU device carries at once, and the lists that say which of
// them each step of the path tracer works on. This file owns warp divergence
// and path queues, and explains how a sample goes through the GPU from its
// camera ray to its pixel
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// pipeline.h explains kernels, launches, and how a GPU traces a ray.
//
// What there is to compute. Each sample of a pixel is one path: a chain of rays
// from the camera to a surface, from there to the next surface, and so on,
// until it meets a light or ends
// (include/umbra/render/backend/integrator/indirect_light.h). The simple way is
// one kernel that follows a path from its start to its end, with one thread per
// path.
//
// The problem. A GPU does not run its threads one by one. It runs them in
// groups of 32, called warps, and the threads of a warp run the same
// instruction at the same time. That works well while all 32 do the same. At an
// `if`, some threads may go one way and the rest the other. The warp then runs
// both ways, one after the other, and the threads that do not take a way stand
// still meanwhile. This is warp divergence:
//
//   a warp in which half of the paths trace a ray, and half shade a wall
//
//     time ──────────────────────────▶
//     16 threads   trace     ·            each · stands still while the
//     16 threads   ·         shade        other half works
//
// Paths part all the time. After one bounce, one path has left the scene, the
// next is at a wall, and a third has ended. A thread that follows one path to
// the end soon shares its warp with 31 threads that do something else, or that
// have nothing left to do.
//
// The solution. The device cuts the work of a path into steps, the wavefront
// stages. It holds about a million paths in memory. One launch runs one stage
// over all of the paths that need it. The next launch runs the next stage. So
// the threads of a warp mostly do the same thing, on 32 different paths. A path
// tracer made like this is a wavefront path tracer (src/device/cpu/paths.h).
//
// Why a million. A thread that reads the GPU's memory waits long for the
// answer. The GPU does not wait with it. It runs other warps meanwhile. That
// works only while other warps have something to do, so the GPU needs many more
// paths than it can run at once.
//
// Path queues. After a stage, some paths need the next one and others do not.
// Suppose that thread i always took path i. Once most paths have ended, each
// warp would hold two or three paths that still go on, and 29 threads with
// nothing to do. So each stage takes its paths from a queue. A path queue is an
// array with the numbers of the paths that wait for a stage, one after another
// and with no gaps, and a count of them. Thread i takes the path at place i of
// the queue, so the paths that go on fill whole warps. The stage before fills
// the queue.
//
// Many threads add to a queue at the same time. Two of them must not write into
// the same place. The GPU has an instruction, an atomic add, that adds 1 to the
// count and gives back what the count was, and no other thread can come in
// between. Say the count is 5. Two threads add at once: one gets 5 and the
// other 6, whichever comes first, and the count is 7. Each writes its path into
// the place that it got. So the order of a queue is by chance, and no result
// depends on it.
//
// The waves. A device renders a step at a time: some sample passes of the
// pixels of a zone, a run of image tiles (src/device/gpu/zone_steps.h). A pass
// is one sample of every pixel
// (include/umbra/contract/pass/image_tile_counter.h). The samples of a step are
// numbered pass after pass. With P pixels in the zone, sample s is of the
// zone's pixel s mod P (zone_pixels.h), in the step's pass number s div P.
// There may be more samples than paths. So the device takes them in waves, each
// as many as fit (WaveSamples). Path i of a wave is the sample first + i. For
// example, with 2²⁰ = 1,048,576 paths:
//
//   zone                              a wave                 a step
//   256 image tiles: 65,536 pixels    16 whole passes        16 passes: 1 wave
//   100 image tiles: 25,600 pixels    40 whole passes        16 passes: 1 wave
//   8160 image tiles: 2,073,600       a part of one pass     1 pass: 2 waves
//
// The stages. Each is one launch, and they run in this order for every wave:
//
//   stage        reads                          writes
//   1 wave       the step's next sample         the wave's samples; the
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
// Stages 3 to 5 run once per bounce, kWavefrontBounces times:
//
//   wave ─▶ camera ─▶ intersect ─▶ shade ─▶ shadow ─┬▶ finish ─▶ gather
//                         ▲                         │
//                         └──────── 8 times ────────┘
//
// An example. A wave has four paths, 0 to 3. Here is what the queues hold:
//
// 1. Camera. Each path gets its ray. The queue of the paths going on holds all
//    four.
// 2. Intersect. The rays of paths 0 and 2 meet a wall, and that of path 3 a
//    lamp. Path 1 meets nothing. It adds the light of the sky, and has ended.
//    The queue of the hits holds paths 0, 2 and 3.
// 3. Shade. Path 3 adds the light of the lamp, and has ended. Paths 0 and 2
//    each draw a point on a light, and the ray of their next bounce. Both go
//    into the shadow queue, and into the queue of the paths going on.
// 4. Shadow. Nothing stands between path 0 and its light, so path 0 adds that
//    light. Something blocks the shadow ray of path 2, which adds nothing.
// 5. Intersect again, and only for paths 0 and 2.
//
// A path that has ended is in no queue, so no stage spends time on it. It keeps
// its place in the arrays, with the light that it found, until stage 7.
//
// The last paths. A path ends when its ray meets nothing or a light, when its
// surface draws no direction to go on, or when Russian roulette ends it, a
// random draw that stops paths of little light
// (include/umbra/render/backend/integrator/path_throughput.h). The host cannot
// know when the last path of a wave ends, unless it waits for the GPU. So it
// queues the launches of 8 bounces, and does not look at the result. Few paths
// are left after those. Stage 6 carries each of them to its end in one thread,
// with the same functions as stages 3 to 5.
//
// Into the film. The device film holds the mean of each pixel's samples. Stage
// 7 adds a wave to it, with one thread per pixel. A wave holds every one of its
// pixels the same number of times, P paths apart. So the thread of a pixel
// finds all of its samples, and no two threads change one pixel at once.
//
// How the stages share the counts. The counts lie in the GPU's memory
// (WaveControl), so a stage reads what the stage before it left, and the host
// reads nothing. Three rules make this work:
//
// - A launch starts one thread per path of the wave, since the host does not
//   know how long the queue is. A thread whose number is past the end of the
//   queue ends at once.
// - The paths going on have two queues. One stage reads the queue of this
//   bounce while another fills the queue of the next. The two swap roles at
//   each bounce: even bounces read queue 0, and odd bounces queue 1.
// - A queue must be empty before a stage fills it. The first thread of an
//   earlier stage empties it, at a time when no thread reads it or adds to it.
//
// The stages also count the rays they trace, by kind, into StepTally. The host
// waits once per step, after stage 7 of the last wave, and reads the tally.
//
// The memory. The host allocates the arrays once, at the device's first render.
// Their size depends on neither the image nor the step. Each quantity has an
// array of its own, over all paths, so a stage reads only what it needs
// (src/device/cpu/paths.h). The host's compiler and the GPU's both read this
// file, so it holds plain data, the same bytes to both.
//
// Source:
// - Samuli Laine, Tero Karras and Timo Aila, "Megakernels Considered Harmful:
//   Wavefront Path Tracing on GPUs", High-Performance Graphics (HPG) 2013,
//   2013, doi:10.1145/2492045.2492060; a stage per launch, and the queues
//   between them.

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

// The most paths that a GPU device carries at once: 2²⁰, about a million. A
// wave holds at most this many samples, whatever the image and the step.
inline constexpr std::uint32_t kPathCapacity = 1U << 20U;

// The bounces that stages 3 to 5 run for each wave. Stage 6 carries the
// paths still going on after them to their end.
inline constexpr std::uint32_t kWavefrontBounces = 8;

// How many samples the wave holds that starts at sample `first` of a step of
// `total` samples over `pixels` pixels:
// - When a pass fits the paths, the wave holds whole passes, as many as fit
//   and are left.
// - When a pass does not fit, the wave holds as many pixels of one pass as
//   fit, and ends where the pass ends.
// So a wave never holds one pixel twice and another once. Stage 7 needs that,
// to sum each pixel in one thread.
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
  // The size of the numbers that place the instance's surface. It says how
  // far the next ray starts off the surface
  // (include/umbra/base/math/reach.h).
  base::math::Reach reach;
};

// The light that a point on a light sends to the camera by way of a surface.
// Stage 4 computes it before anyone knows whether the surface sees that point.
// So it waits here for the shadow ray, and adds to the path only if the ray
// meets nothing (include/umbra/render/backend/integrator/direct_light.h).
struct PendingLight {
  // The ray from the surface to the light.
  render::backend::integrator::ShadowRay ray;
  // The light, at the wavelengths of the path.
  render::backend::spectrum::SampledSpectrum light;
};

// What a step counts as its waves run, for the host to read once the step
// ends. The counts are plain integers, since the threads add to them with
// atomic adds, which take plain integers. The host gives them their types as it
// reads them (render.cc).
struct StepTally {
  // The samples the step dropped as not finite.
  std::uint64_t dropped = 0;
  // The camera rays the step traced: one per sample.
  std::uint64_t camera_rays = 0;
  // The rays the step's paths went on along after a surface.
  std::uint64_t bounce_rays = 0;
  // The shadow rays the step traced.
  std::uint64_t shadow_rays = 0;
  // The light samples that a learning render kept (learning.h). Stage 7's
  // threads add them atomically.
  std::uint64_t light_samples = 0;
};

// The counts that the stages share in the GPU's memory: how long each queue is,
// and how far the step and the wave have come. The host zeroes them before
// each step.
struct WaveControl {
  // The entries of each of the two queues of paths going on. After an even
  // number of bounces, the stages take the first.
  std::array<std::uint32_t, 2> going{};
  // The entries of the hits' queue.
  std::uint32_t hits = 0;
  // The entries of the shadow queue.
  std::uint32_t shadows = 0;
  // The bounces the paths of the wave made before the stage that runs.
  std::uint32_t bounces = 0;
  // The samples of the wave.
  std::uint32_t samples = 0;
  // The first sample of the wave, among the step's.
  std::uint64_t first = 0;
  // The first sample of the next wave.
  std::uint64_t next = 0;
  // What the step counted. Stage 7's threads add the samples they drop
  // atomically. The first thread of stages 3 and 5 adds the rays of its
  // queue. Stage 6's threads add the rays they trace atomically.
  StepTally tally;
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
  // The path throughput β of each path: the share of the light met by its ray
  // that reaches the camera
  // (include/umbra/render/backend/integrator/path_throughput.h).
  render::backend::spectrum::SampledSpectrum* UMBRA_NULLABLE throughputs =
      nullptr;
  // How each path's ray was drawn. It weighs the light of a lamp that the ray
  // meets, which the path could also have found by a shadow ray.
  render::backend::integrator::Scattering* UMBRA_NULLABLE scatterings = nullptr;
  // What each path's ray met.
  PathHit* UMBRA_NULLABLE hits = nullptr;
  // The light each path waits to add, once its shadow ray is traced.
  PendingLight* UMBRA_NULLABLE pending = nullptr;
  // The two queues of the paths going on: the first for an even number of
  // bounces made, the second for an odd one.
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
