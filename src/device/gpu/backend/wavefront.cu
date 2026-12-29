// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The programs that run on the GPU: one ray generation program per stage of the
// path tracer, and the programs that OptiX calls while it traces a ray.
// pipeline.h explains what each kind of program is and how OptiX runs it.
// paths.h explains the stages, and how a sample goes through them by way of the
// queues.
//
// What a path computes at each stage is not written here. It is in the
// single-source functions of the rendering modules, which a CPU device's stages
// call too (src/device/cpu/stages.cc, include/umbra/base/core/single_source.h).
// So both render the same light. Here is only what a GPU does in its own way:
// where the paths lie, how the threads share the queues, and how OptiX traces a
// ray.
//
// What happens at a hit. The closest-hit program writes what the ray met into
// the path's slot. The normal of a triangle comes from its vertices, and that
// of a light's shape from the intersection program. Both are in the object's
// own space, and the instance's transform at the ray's time carries them to the
// world. The program also finds where the rays that leave the point start, off
// the surface (include/umbra/base/math/reach.h). For a triangle, which the
// hardware tests, NVIDIA's OptiX Toolkit finds them, as it bounds the rounding
// of that test. For a light's shape, which the intersection program tests in
// software, they follow from the point's reach, as on a CPU device.
//
// A shadow ray only asks whether anything is in the way. So it stops at the
// first thing it meets, and runs no closest-hit program. The miss program tells
// both kinds of ray that they met nothing.

#include <optix.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "launch.h"
#include "learning_records.cuh"
#include "optix_values.cuh"
#include "paths.h"
#include "triangle_surface.cuh"
#include "umbra/base/bridge/optix/programs.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/guiding/streamed_region.h"
#include "umbra/render/backend/integrator/camera_samples.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/indirect_light.h"
#include "umbra/render/backend/integrator/light_met.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/integrator/surface_met.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/material/base_color.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "zone_pixels.h"

// The launch's parameters, the same for every thread (launch.h). OptiX fills
// them from what the host wrote before the step. The name is the one
// that the pipeline's compile options give (pipeline.cc).
extern "C" {
__constant__ umbra::device::gpu::backend::LaunchParams params;
}

namespace umbra::device::gpu::backend {
namespace {

namespace integrator = render::backend::integrator;
namespace light = render::backend::light;
namespace spectrum = render::backend::spectrum;
using base::math::World;

// The array of T at `address` in the GPU's memory.
template <typename T>
__device__ T* ArrayAt(CUdeviceptr address) {
  return reinterpret_cast<T*>(address);
}

// The element at `position` of the array of T at `address` in the GPU's
// memory. The caller has checked that the position lies within the array.
template <typename T>
__device__ T Load(CUdeviceptr address, std::uint32_t position) {
  return ArrayAt<const T>(address)[position];
}

// The counts that the stages share.
__device__ WaveControl& Control() { return *params.paths.control; }

// The thread's index in its launch: a path's entry in a queue, or a pixel.
__device__ std::uint32_t Thread() { return optixGetLaunchIndex().x; }

// The spectral tables that turn colors into spectra and back.
__device__ const spectrum::SpectralTables& Tables() {
  return *ArrayAt<const spectrum::SpectralTables>(params.spectral_tables);
}

// The emitters that the lights sample, as the rendering modules view them.
__device__ light::EmitterTable Emitters() {
  const EmitterAddresses& arrays = params.emitters;
  return {
      .emitters = {ArrayAt<const light::Emitter>(arrays.emitters),
                   arrays.emitter_count},
      .placements = {ArrayAt<const light::Placement>(arrays.placements),
                     arrays.placement_count},
      .cumulative = {ArrayAt<const float>(arrays.cumulative),
                     arrays.cumulative_count},
      .infinite = {ArrayAt<const light::EmitterIndex>(arrays.infinite),
                   arrays.infinite_count},
      .scene = arrays.scene,
  };
}

// The frame's guiding field, in the GPU's memory, or null for none.
__device__ const render::backend::guiding::GuidingField* Field() {
  return ArrayAt<const render::backend::guiding::GuidingField>(params.field);
}

// The frame's guiding field when the product has a guiding var, or null.
__device__ const render::backend::guiding::GuidingField* ShownField() {
  return ArrayAt<const render::backend::guiding::GuidingField>(
      params.shown_field);
}

// What a vertex reads of the scene: the lights, the spectral tables and the
// frame's guiding field, if the device holds one.
__device__ integrator::ShadingScene SceneOf() {
  return {.lights = Emitters(), .tables = &Tables(), .field = Field()};
}

// The pixels of the step's zone.
__device__ std::uint64_t PixelCount() { return params.zone_pixels; }

// The pixel at `position` of the step's zone, counted image tile after image
// tile (zone_pixels.h).
__device__ base::math::Point2i<base::math::Raster> PixelAt(
    std::uint64_t position) {
  return ZonePixelAt({ArrayAt<const ImageTileSpan>(params.image_tiles),
                      params.image_tile_count},
                     params.zone, position);
}

// The base color of the triangle `triangle` of the prototype `prototype`:
// the base color of its material. A prototype or a material out of the
// tables shows the fallback material's color. So does a prototype without
// materials.
__device__ base::colorimetry::Color TriangleBaseColor(std::uint32_t prototype,
                                                      std::uint32_t triangle) {
  const base::colorimetry::Color fallback{
      .rgb = {render::backend::material::kFallbackBaseColor,
              render::backend::material::kFallbackBaseColor,
              render::backend::material::kFallbackBaseColor}};
  if (prototype >= params.prototype_count) {
    return fallback;
  }
  const PrototypeMaterials held =
      Load<PrototypeMaterials>(params.prototype_materials, prototype);
  std::uint32_t index = 0;
  if (held.triangle_count > 0) {
    if (triangle >= held.triangle_count) {
      return fallback;
    }
    index = Load<std::uint32_t>(held.triangle_materials, triangle);
  }
  if (index >= held.material_count) {
    return fallback;
  }
  // A contract::prim::MaterialId is its 32-bit number.
  const std::uint32_t material = Load<std::uint32_t>(held.materials, index);
  return material < params.base_color_count
             ? Load<base::colorimetry::Color>(params.base_colors, material)
             : fallback;
}

// The base color of what `hit` met: a triangle's material's, or a light's
// color.
__device__ base::colorimetry::Color BaseColorOf(const PathHit& hit) {
  return hit.kind == HitKind::kLight
             ? Load<base::colorimetry::Color>(params.light_colors, hit.id)
             : TriangleBaseColor(hit.id, hit.element);
}

// The surface that `ray` met at `hit`, as the rendering modules take it.
__device__ integrator::SurfaceMet SurfaceMetOf(const PathRay& ray,
                                               const PathHit& hit) {
  return {
      .origin = ray.origin,
      .direction = ray.direction,
      .time = ray.time,
      .parameter = hit.parameter,
      .surface = hit.surface,
      .base_color = BaseColorOf(hit),
  };
}

// The ray of `path`, after `bounces` bounces, as the light it meets weighs
// it.
__device__ integrator::ArrivingPath ArrivingOf(std::uint32_t path,
                                               std::uint32_t bounces) {
  const PathArrays& paths = params.paths;
  return {
      .throughput = paths.throughputs[path],
      .scattering = paths.scatterings[path],
      .wavelengths = paths.wavelengths[path],
      .bounces = integrator::BounceCount(bounces),
  };
}

// Adds `light` to the light that `path` has gathered.
__device__ void AddLight(std::uint32_t path,
                         const spectrum::SampledSpectrum& light) {
  spectrum::SampledSpectrum& gathered = params.paths.light[path];
  gathered = gathered + light;
}

// Appends `path` to the queue `queue`, whose entries `size` counts. atomicAdd
// gives each thread a place of its own, however many add at once.
__device__ void Push(std::uint32_t* queue, std::uint32_t& size,
                     std::uint32_t path) {
  queue[atomicAdd(&size, 1U)] = path;
}

// Where the ray of a path ends.
enum class RayFate : std::uint8_t {
  // It met something, which the path's slot holds.
  kMet,
  // It left the scene.
  kLeft,
};

// Traces the ray of `path`, after `bounces` bounces, and tells where it
// ended. The closest-hit program writes the hit into the path's
// slot. A camera ray, of no bounce, that meets a surface keeps it as its
// path's first. A ray that meets nothing leaves the scene, and adds the
// light of the infinite emitters it sees to its path. The ray carries its
// time, so it meets a moving instance where it is at that time. It sees
// every instance, and runs no any-hit program.
__device__ RayFate TraceRay(std::uint32_t path, std::uint32_t bounces) {
  const PathRay& ray = params.paths.rays[path];
  unsigned int slot = path;
  unsigned int met = 0;
  base::bridge::optix::Trace(params.top,
                             {
                                 .origin = Float3Of(ray.origin),
                                 .direction = Float3Of(ray.direction),
                                 .t_min = ray.t_min,
                                 .t_max = ray.t_max,
                                 .time = ray.time,
                             },
                             {
                                 .mask = OptixVisibilityMask(0xFF),
                                 .flags = OPTIX_RAY_FLAG_DISABLE_ANYHIT,
                                 .sbt_offset = 0,
                                 .sbt_stride = 1,
                                 .miss_record = 0,
                             },
                             slot, met);
  if (met != 0) {
    if (bounces == 0) {
      params.paths.first[path] = integrator::FirstSurfaceAt(
          SurfaceMetOf(ray, params.paths.hits[path]), ShownField());
    }
    return RayFate::kMet;
  }
  AddLight(path, integrator::EscapedLight(
                     Emitters(), ArrivingOf(path, bounces),
                     {.direction = ray.direction, .time = ray.time}, Tables()));
  return RayFate::kLeft;
}

// Traces the ray of `path`, after `bounces` bounces, as TraceRay does, and
// tells where it ended. In a learning render, the record of the bounce
// before the ray keeps the path's light before it, and how far the ray went.
__device__ RayFate IntersectPath(std::uint32_t path, std::uint32_t bounces) {
  // The ray of a path that meets nothing adds the light it sees, so the
  // record keeps the light from before the trace.
  const spectrum::SampledSpectrum before = params.paths.light[path];
  const RayFate fate = TraceRay(path, bounces);
  EndRecord(params.learning, path, bounces, before,
            integrator::LightDistance(
                params.paths.rays[path].direction,
                fate == RayFate::kMet
                    ? std::optional(params.paths.hits[path].parameter)
                    : std::nullopt));
  return fate;
}

// What a path does at the hit its ray met.
enum class PathFate : std::uint8_t {
  // The path ends there: its ray met a light, its BSDF drew no direction,
  // or Russian roulette ended it.
  kEnds,
  // The path goes on, along the ray it holds.
  kGoesOn,
};

// Whether a light waits for a path's shadow ray.
enum class ShadowFate : std::uint8_t {
  // No light waits: the light drawn is black.
  kNone,
  // The path's PendingLight waits for its shadow ray.
  kPending,
};

// What a path leaves at the hit it shades.
struct Shaded {
  // Whether it goes on.
  PathFate fate = PathFate::kEnds;
  // Whether a light waits for its shadow ray.
  ShadowFate shadow = ShadowFate::kNone;
};

// Adds to `path` the light of the light its ray met at `hit`, after
// `bounces` bounces.
__device__ void AddEmitterLight(std::uint32_t path, std::uint32_t bounces,
                                const PathRay& ray, const PathHit& hit) {
  AddLight(path, integrator::EmitterLight(
                     Emitters(), ArrivingOf(path, bounces),
                     {
                         .emitter = light::EmitterIndex(hit.element),
                         .side = hit.side,
                         .normal = hit.surface.normal,
                         .origin = ray.origin,
                         .direction = ray.direction,
                         .time = ray.time,
                         .parameter = hit.parameter,
                     },
                     Tables()));
}

// Moves `path` on along `next`, the ray, the weight and the scattering of
// its next bounce, at the time of its ray.
__device__ void GoOn(std::uint32_t path, const integrator::Continuation& next) {
  const PathArrays& paths = params.paths;
  PathRay& ray = paths.rays[path];
  ray = {
      .origin = next.origin,
      .direction = next.direction,
      .time = ray.time,
      .t_min = base::math::RayParameter<float>(0.0F),
      .t_max =
          base::math::RayParameter<float>(std::numeric_limits<float>::max()),
  };
  paths.throughputs[path] = next.bounce.path.throughput;
  paths.scatterings[path] = next.bounce.scattering;
  paths.samplers[path] = integrator::NextVertex(paths.samplers[path]);
}

// Shades the hit that the ray of `path` met, after `bounces` bounces.
//
// - A light adds its light to the path, which ends there.
// - A surface writes the light of a point drawn on a light into the path's
//   PendingLight, unless it is black. It draws the ray along which the path
//   goes on, if it does. With a guiding field, the BSDF and the field draw
//   that ray together (include/umbra/render/backend/integrator/guided_bsdf.h).
//   In a learning render, the path keeps a record of the bounce.
__device__ Shaded ShadePath(std::uint32_t path, std::uint32_t bounces) {
  const PathArrays& paths = params.paths;
  const PathRay& ray = paths.rays[path];
  const PathHit hit = paths.hits[path];
  if (hit.kind == HitKind::kLight) {
    AddEmitterLight(path, bounces, ray, hit);
    return {};
  }
  const integrator::VertexShading shading =
      integrator::ShadeVertex<render::backend::guiding::StreamedRegion>(
          {
              .shaded = integrator::ShadedPointAt(SurfaceMetOf(ray, hit)),
              .wavelengths = paths.wavelengths[path],
              .path =
                  {
                      .throughput = paths.throughputs[path],
                      .ratios =
                          integrator::RatiosAfter(paths.scatterings[path]),
                  },
          },
          paths.samplers[path], SceneOf(), integrator::BounceCount(bounces));
  Shaded shaded;
  if (!integrator::IsBlack(shading.direct.light)) {
    paths.pending[path] = {.ray = shading.direct.shadow_ray,
                           .light = shading.direct.light};
    shaded.shadow = ShadowFate::kPending;
  }
  if (shading.next.has_value()) {
    GoOn(path, *shading.next);
    KeepBounce(params.learning, path, bounces, *shading.next);
    shaded.fate = PathFate::kGoesOn;
  }
  return shaded;
}

// Traces the shadow ray of `path`, from the surface at t = 0 to the point on
// the light at t = 1. When nothing blocks it, adds the light that waits for it
// to the path. The register starts as blocked. A ray that ends at a hit runs no
// program, and only the miss program clears it.
__device__ void TraceShadow(std::uint32_t path) {
  const PendingLight pending = params.paths.pending[path];
  unsigned int slot = path;
  unsigned int blocked = 1;
  base::bridge::optix::Trace(params.top,
                             {
                                 .origin = Float3Of(pending.ray.origin),
                                 .direction = Float3Of(pending.ray.direction),
                                 .t_min = base::math::RayParameter<float>(0.0F),
                                 .t_max = base::math::RayParameter<float>(1.0F),
                                 .time = params.paths.rays[path].time,
                             },
                             {
                                 .mask = OptixVisibilityMask(0xFF),
                                 .flags = OPTIX_RAY_FLAG_DISABLE_ANYHIT |
                                          OPTIX_RAY_FLAG_DISABLE_CLOSESTHIT |
                                          OPTIX_RAY_FLAG_TERMINATE_ON_FIRST_HIT,
                                 .sbt_offset = 0,
                                 .sbt_stride = 1,
                                 .miss_record = 0,
                             },
                             slot, blocked);
  if (blocked == 0) {
    AddLight(path, pending.light);
  }
}

// Writes `hit` into the slot of the path whose ray met it, and tells the
// ray that it met something. The hit is passed by value: OptiX's
// unoptimized compile of a debug build loses a reference to a closest-hit
// program's temporary.
__device__ void ReportHit(PathHit hit) {
  params.paths.hits[optixGetPayload_0()] = hit;
  optixSetPayload_1(1);
}

// Adds the bounce and shadow rays a thread of stage 6 traced to the
// step's. Few paths reach stage 6, so the atomics are few.
__device__ void AddFinishedRays(std::uint64_t bounce_rays,
                                std::uint64_t shadow_rays) {
  static_assert(kWavefrontBounces > 0,
                "stage 6 traces no camera ray: stage 3 traces them all");
  atomicAdd(reinterpret_cast<unsigned long long*>(&Control().tally.bounce_rays),
            static_cast<unsigned long long>(bounce_rays));
  atomicAdd(reinterpret_cast<unsigned long long*>(&Control().tally.shadow_rays),
            static_cast<unsigned long long>(shadow_rays));
}

// Takes `sums`, the wave's samples of the pixel of the step's sample
// `sample`, into the device film. The pixel's count in the film says how many
// samples its means hold: the host has the film set to zero before the first
// step of a product, and after each hand-over (src/device/gpu/zone_steps.h).
// Counts the samples dropped.
__device__ void FoldIntoFilm(const integrator::PixelSums& sums,
                             std::uint64_t sample) {
  // A sample is dropped only after a fault, so the atomic is rare.
  if (sums.dropped() > base::quantity::SampleCount()) {
    atomicAdd(reinterpret_cast<unsigned long long*>(&Control().tally.dropped),
              static_cast<unsigned long long>(sums.dropped().Value()));
  }
  const base::math::Point2i<base::math::Raster> pixel =
      PixelAt(sample % PixelCount());
  const base::quantity::PixelIndex index =
      contract::film::PixelIndexOf(params.window, pixel);
  const std::span<float> film{reinterpret_cast<float*>(params.film),
                              params.layout.floats.Value()};
  render::backend::pixel::AccumulatePixel(
      render::backend::pixel::Exposed(sums.Mean(),
                                      params.camera.exposure_scale),
      {.before =
           contract::film::SamplesOf(film.subspan(index.Position(), 1).front()),
       .batch = sums.samples()},
      index, params.layout, film);
}

// The sampler of sample `sample` of the step, at its pixel and its pass.
// A sample's pixel is the zone's pixel sample % pixels, and its pass is the
// step's pass sample / pixels.
__device__ render::backend::sampler::Sampler SamplerOf(std::uint64_t sample) {
  const std::uint64_t pixels = PixelCount();
  const base::math::Point2i<base::math::Raster> pixel =
      PixelAt(sample % pixels);
  const base::quantity::PassIndex pass =
      params.passes.first +
      base::quantity::PassCount(static_cast<std::uint32_t>(sample / pixels));
  const integrator::PixelSampling sampling{
      .camera = &params.camera,
      .sampler_cache = reinterpret_cast<const void*>(params.sampler_cache),
      .spectral_tables = &Tables(),
      .frame = params.frame,
      .passes = params.passes,
  };
  return integrator::SamplerOf(sampling, pixel, pass);
}

}  // namespace
}  // namespace umbra::device::gpu::backend

// The programs, by the names that the pipeline looks them up with
// (pipeline.cc). OptiX knows each program's kind by the prefix of its name.
// NOLINTBEGIN(readability-identifier-naming): OptiX's semantic prefixes.

namespace backend = umbra::device::gpu::backend;

// Stage 1, in one thread: starts the next wave of the step. It takes the
// samples that WaveSamples gives, queues every path for the first bounce,
// and empties the other queues.
extern "C" __global__ void __raygen__wave() {
  backend::WaveControl& control = backend::Control();
  const std::uint64_t total =
      backend::PixelCount() *
      static_cast<std::uint64_t>(params.passes.size().Value());
  const std::uint64_t first = control.next;
  const std::uint32_t samples =
      backend::WaveSamples(first, backend::PixelCount(), total);
  control.first = first;
  control.samples = samples;
  control.next = first + samples;
  control.going = {samples, 0};
  control.hits = 0;
  control.shadows = 0;
  control.bounces = 0;
}

// Stage 2: starts each path of the wave. A path starts with its sampler,
// its camera ray and its wavelengths, no light, and the weight of a path
// that has bounced nowhere. Path i is sample first + i of the step.
extern "C" __global__ void __raygen__camera() {
  namespace integrator = umbra::render::backend::integrator;
  const backend::WaveControl& control = backend::Control();
  const std::uint32_t path = backend::Thread();
  if (path >= control.samples) {
    return;
  }
  const std::uint64_t sample = control.first + path;
  const umbra::base::math::Point2i<umbra::base::math::Raster> pixel =
      backend::PixelAt(sample % backend::PixelCount());
  const umbra::render::backend::sampler::Sampler sampler =
      backend::SamplerOf(sample);
  const umbra::render::backend::camera::CameraRay ray =
      umbra::render::backend::camera::GenerateRay(
          params.camera, pixel, integrator::DrawCameraSamples(sampler));
  const backend::PathArrays& paths = params.paths;
  paths.samplers[path] = sampler;
  paths.rays[path] = {
      .origin = ray.origin,
      .direction = ray.direction,
      .time = ray.time,
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  paths.wavelengths[path] = integrator::DrawWavelengths(sampler);
  paths.light[path] = {};
  paths.first[path] = {};
  paths.throughputs[path] =
      umbra::render::backend::spectrum::SampledSpectrum(1.0F);
  paths.scatterings[path] = {};
  paths.going[0][path] = path;
  backend::StartRecords(params.learning, path);
}

// Stage 3: traces the ray of each path that goes on. Queues each path whose
// ray met something. Its first thread empties the queue of the paths that
// go on after this bounce, and the shadow queue, which stage 4 fills. It
// also counts the rays of the queue: camera rays at no bounce.
extern "C" __global__ void __raygen__intersect() {
  backend::WaveControl& control = backend::Control();
  const std::uint32_t entry = backend::Thread();
  const std::uint32_t bounces = control.bounces;
  if (entry == 0) {
    control.going[(bounces + 1) % 2] = 0;
    control.shadows = 0;
    (bounces == 0 ? control.tally.camera_rays : control.tally.bounce_rays) +=
        control.going[bounces % 2];
  }
  if (entry >= control.going[bounces % 2]) {
    return;
  }
  const std::uint32_t path = params.paths.going[bounces % 2][entry];
  if (backend::IntersectPath(path, bounces) == backend::RayFate::kMet) {
    backend::Push(params.paths.hit_queue, control.hits, path);
  }
}

// Stage 4: shades each hit of the wave. Queues the paths that wait for a
// shadow ray, and the paths that go on. A path may join both queues.
extern "C" __global__ void __raygen__shade() {
  backend::WaveControl& control = backend::Control();
  const std::uint32_t entry = backend::Thread();
  if (entry >= control.hits) {
    return;
  }
  const std::uint32_t bounces = control.bounces;
  const std::uint32_t path = params.paths.hit_queue[entry];
  const backend::Shaded shaded = backend::ShadePath(path, bounces);
  if (shaded.shadow == backend::ShadowFate::kPending) {
    backend::Push(params.paths.shadow_queue, control.shadows, path);
  }
  if (shaded.fate == backend::PathFate::kGoesOn) {
    const std::uint32_t next = (bounces + 1) % 2;
    backend::Push(params.paths.going[next], control.going[next], path);
  }
}

// Stage 5: traces each shadow ray of the wave. Its first thread counts the
// bounce and the shadow rays, and empties the hits' queue, which stage 3
// fills next.
extern "C" __global__ void __raygen__shadow() {
  backend::WaveControl& control = backend::Control();
  const std::uint32_t entry = backend::Thread();
  if (entry == 0) {
    ++control.bounces;
    control.hits = 0;
    control.tally.shadow_rays += control.shadows;
  }
  if (entry >= control.shadows) {
    return;
  }
  backend::TraceShadow(params.paths.shadow_queue[entry]);
}

// Stage 6: carries each path still going on to its end, in one thread,
// bounce after bounce, with the functions of stages 3 to 5. Counts the rays
// it traces, all past the first bounce.
extern "C" __global__ void __raygen__finish() {
  const backend::WaveControl& control = backend::Control();
  const std::uint32_t entry = backend::Thread();
  const std::uint32_t bounces = control.bounces;
  if (entry >= control.going[bounces % 2]) {
    return;
  }
  const std::uint32_t path = params.paths.going[bounces % 2][entry];
  std::uint64_t bounce_rays = 0;
  std::uint64_t shadow_rays = 0;
  for (std::uint32_t bounce = bounces;; ++bounce) {
    ++bounce_rays;
    if (backend::IntersectPath(path, bounce) == backend::RayFate::kLeft) {
      break;
    }
    const backend::Shaded shaded = backend::ShadePath(path, bounce);
    if (shaded.shadow == backend::ShadowFate::kPending) {
      backend::TraceShadow(path);
      ++shadow_rays;
    }
    if (shaded.fate == backend::PathFate::kEnds) {
      break;
    }
  }
  backend::AddFinishedRays(bounce_rays, shadow_rays);
}

// Stage 7: folds the samples of the wave into the device film. Each thread
// takes one pixel: the wave holds each pixel the same number of times, P
// paths apart (WaveSamples). So no two threads update a pixel at once. The
// thread sums the pixel's samples, and takes their mean into the pixel's
// running mean, weighed by the samples it kept. The sample of a path is its
// light, as the observer sees it, and its first surface. A sample that is
// not finite is dropped and counted.
extern "C" __global__ void __raygen__gather() {
  namespace integrator = umbra::render::backend::integrator;
  const backend::WaveControl& control = backend::Control();
  const std::uint32_t lead = backend::Thread();
  const std::uint64_t pixels = backend::PixelCount();
  if (lead >= control.samples || lead >= pixels) {
    return;
  }
  integrator::PixelSums sums;
  const backend::PathArrays& paths = params.paths;
  for (std::uint64_t path = lead; path < control.samples; path += pixels) {
    sums.Add(integrator::PathSampleOf(paths.light[path],
                                      paths.wavelengths[path],
                                      paths.first[path], backend::Tables()));
    backend::KeepSamples(params.learning, static_cast<std::uint32_t>(path),
                         paths.light[path],
                         backend::Control().tally.light_samples);
  }
  backend::FoldIntoFilm(sums, control.first + lead);
}

// The miss program, of every ray. It clears the register that tells whether
// the ray met something. A shadow ray's starts as blocked, and any other's
// starts clear.
extern "C" __global__ void __miss__wavefront() { optixSetPayload_1(0); }

// The closest-hit program of triangles. The geometric normal of a triangle
// with vertices p0, p1, p2 is (p1 − p0) × (p2 − p0). It points to the side
// from which the vertices wind counter-clockwise. OptiX gives the vertices
// in object space, at the ray's time for a deforming GAS. The instance's
// transform at the ray's time carries the normal to the world, which is
// then turned to face the ray. So a two-sided surface shows the side the
// ray came from. The instance id is the prototype's id. The OptiX Toolkit
// finds the point met and the starts of the rays that leave it
// (TriangleSurfaceAt).
extern "C" __global__ void __closesthit__triangle() {
  using ObjectPoint = umbra::base::math::Pointf<umbra::base::math::Object>;
  std::array<float3, 3> vertices{};
  optixGetTriangleVertexData(vertices.data());
  const auto first = backend::ValueOf<ObjectPoint>(vertices[0]);
  const auto second = backend::ValueOf<ObjectPoint>(vertices[1]);
  const auto third = backend::ValueOf<ObjectPoint>(vertices[2]);
  const auto to_world = backend::ObjectToWorld<umbra::base::math::Object>();
  const umbra::base::math::Normalf<umbra::base::math::World> world =
      to_world(umbra::base::math::Normalf<umbra::base::math::Object>::Along(
          umbra::base::math::Cross(second - first, third - first)));
  backend::ReportHit({
      .kind = backend::HitKind::kPrototype,
      .side = umbra::render::backend::light::EmitterSide::kFront,
      .id = optixGetInstanceId(),
      .element = optixGetPrimitiveIndex(),
      .parameter = umbra::base::bridge::optix::RayMax(),
      .surface = backend::TriangleSurfaceAt(
          vertices,
          umbra::base::math::Dot(world, backend::RayDirection()) > 0.0F
              ? -world
              : world),
  });
}

// The intersection program of the lights' shapes. OptiX runs it when the ray
// enters the box of a light's GAS. It intersects the ray with the light's
// shape, in the light's own space. The instance id, which is the light's id,
// finds the shape. It reports the hit's t, with the shape's normal in the
// light's space as three attributes. OptiX accepts the hit only when t lies
// within the ray's current interval.
extern "C" __global__ void __intersection__light_shape() {
  const auto* const shapes =
      reinterpret_cast<const umbra::render::backend::light::LightShape*>(
          params.light_shapes);
  const umbra::render::backend::light::ShapeRay ray{
      .origin =
          backend::ValueOf<umbra::base::math::Pointf<umbra::base::math::Light>>(
              optixGetObjectRayOrigin()),
      .direction = backend::ValueOf<
          umbra::base::math::Vectorf<umbra::base::math::Light>>(
          optixGetObjectRayDirection()),
      .t_min = umbra::base::bridge::optix::RayMin(),
      .t_max = umbra::base::bridge::optix::RayMax(),
  };
  const umbra::render::backend::light::ShapeHit hit =
      umbra::render::backend::light::Intersect(shapes[optixGetInstanceId()],
                                               ray);
  if (umbra::render::backend::light::IsHit(hit)) {
    // Handed over as its components, which OptiX's attributes carry.
    const umbra::base::math::Vectorf<umbra::base::math::Light> normal =
        hit.normal.AsVector();
    umbra::base::bridge::optix::ReportIntersection(
        hit.parameter, 0, __float_as_uint(normal.x()),
        __float_as_uint(normal.y()), __float_as_uint(normal.z()));
  }
}

// The closest-hit program of the lights' shapes. The normal that the
// intersection program handed over is in the light's space. The light's
// transform at the ray's time carries it to the world. A light emits from
// one side, so the side met is kept (light::FacingOf). The instance's index
// in the IAS names its emitter. The point met, and the starts of the rays
// that leave it, follow from the point's reach, as on a CPU device
// (integrator::SurfacePointAlong).
extern "C" __global__ void __closesthit__light() {
  const auto to_world = backend::ObjectToWorld<umbra::base::math::Light>();
  const umbra::render::backend::light::EmitterFacing facing =
      umbra::render::backend::light::FacingOf(
          to_world,
          umbra::base::math::Normalf<umbra::base::math::Light>::Along(
              {__uint_as_float(optixGetAttribute_0()),
               __uint_as_float(optixGetAttribute_1()),
               __uint_as_float(optixGetAttribute_2())}),
          backend::RayDirection());
  const unsigned int light = optixGetInstanceId();
  const auto* const shapes =
      reinterpret_cast<const umbra::render::backend::light::LightShape*>(
          params.light_shapes);
  backend::ReportHit({
      .kind = backend::HitKind::kLight,
      .side = facing.side,
      .id = light,
      .element = backend::Load<std::uint32_t>(params.instance_emitters,
                                              optixGetInstanceIndex()),
      .parameter = umbra::base::bridge::optix::RayMax(),
      .surface = umbra::render::backend::integrator::SurfacePointAlong(
          backend::RayOrigin(),
          umbra::base::math::Directionf<umbra::base::math::World>::FromUnit(
              backend::RayDirection()),
          umbra::base::bridge::optix::RayMax(), facing.normal,
          umbra::base::math::ReachOf(
              umbra::render::backend::light::BoundsOf(shapes[light]),
              to_world)),
  });
}

// NOLINTEND(readability-identifier-naming)
