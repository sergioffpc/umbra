// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The wavefront stages of a CPU device over a tile.
// src/device/cpu/paths.h says what each wavefront stage reads and writes.
// include/umbra/render/backend/integrator/direct_light.h explains the light
// they compute.
//
// How a thread renders a tile:
//
// 1. RenderTile cuts the tile into blocks of at most kPixelsPerBlock
//    pixels. A tile of kTileSize is one block.
// 2. RenderBlock clears the block's sums. It then renders the batch's
//    passes in waves, with as many passes a wave as the buffer has room for.
// 3. A wave starts its paths at the camera. Its path i is the sample of
//    pixel i modulo the block's pixels.
// 4. The wave then bounces. It intersects the rays of the paths still going,
//    shades what they met, and traces the shadow rays. A ray that meets
//    nothing adds the light of the domes and distant lights, and its path
//    ends. A path that goes on queues itself for the next bounce. The wave
//    bounces until no path goes on.
// 5. The wave adds each path's sample to its pixel's sums: its light, and
//    what its camera ray met first. The sums drop a sample that is not
//    finite (include/umbra/render/backend/integrator/pixel_sums.h). After the
//    last wave, each pixel's mean, exposed by the camera, goes into the device
//    film, weighed by the samples the pixel kept. The thread counts the samples
//    dropped.
//
// The thread also counts the rays it traces, by kind: each stage adds the
// rays of its queue to the thread's counts.
//
// A path that ends keeps its slot, and its light, until the wave gathers it.
// The next wave starts every slot anew. A pixel adds its samples in the order
// of their passes, whatever the tiles and the waves. So the image is the same
// at any size of tile.

#include "stages.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "held.h"
#include "paths.h"
#include "render.h"
#include "trace.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/integrator/camera_samples.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/indirect_light.h"
#include "umbra/render/backend/integrator/light_met.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/integrator/surface_met.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::device::cpu::internal {
namespace {

// The pixels a thread renders at once: some of a tile's pixels, row by row.
struct Block {
  // The tile the pixels belong to.
  contract::product::PixelWindow tile;
  // The first pixel, counted along the rows of the tile.
  std::uint32_t first = 0;
  // How many pixels there are, at most kPixelsPerBlock.
  std::uint32_t pixels = 0;
};

// The passes one wave renders, over the pixels of a block.
struct Wave {
  // The pixels.
  Block block;
  // The first pass, and how many.
  base::quantity::PassIndex first_pass;
  // See first_pass.
  base::quantity::PassCount passes;

  // The wave's paths, at most kPathsPerWave.
  [[nodiscard]] std::uint32_t paths() const [[clang::nonblocking]] {
    return block.pixels * passes.Value();
  }
};

// A pixel of the image, by its column and its row.
struct Pixel {
  std::int32_t column = 0;
  std::int32_t row = 0;
};

// The pixel at `position` in `block`, counted from the block's first pixel.
Pixel PixelOf(const Block& block, std::uint32_t position)
    [[clang::nonblocking]] {
  const auto along = static_cast<std::int32_t>(block.first + position);
  const std::int32_t width = block.tile.width();
  return {
      .column = block.tile.first.x() + (along % width),
      .row = block.tile.first.y() + (along / width),
  };
}

// The tables of `state` that turn colors into spectra and back.
const render::backend::spectrum::SpectralTables& TablesOf(
    const RenderState& state) [[clang::nonblocking]] {
  const render::backend::spectrum::SpectralTables* UMBRA_NULLABLE const tables =
      state.film.spectral_tables.get();
  UMBRA_ASSERT(tables != nullptr,
               "StartProduct makes the tables before any batch");
  return *tables;
}

// What the batch's pixels are sampled with.
render::backend::integrator::PixelSampling SamplingOf(const RenderState& state)
    [[clang::nonblocking]] {
  return {
      .camera = &state.inputs.camera,
      .sampler_cache = state.film.sampler_cache.data(),
      .spectral_tables = &TablesOf(state),
      .frame = state.inputs.frame,
      .passes = state.inputs.passes,
  };
}

// Stage 1: starts each path of `wave`. A path starts with its sampler, its
// camera ray and its wavelengths, no light, and the weight of a path that
// has bounced nowhere. Queues every path for the first bounce.
void StartPaths(const RenderState& state, const Wave& wave, PathBuffer& paths)
    [[clang::nonblocking]] {
  const render::backend::integrator::PixelSampling sampling = SamplingOf(state);
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    const Pixel pixel = PixelOf(wave.block, path % wave.block.pixels);
    const base::quantity::PassIndex pass =
        wave.first_pass + base::quantity::PassCount(path / wave.block.pixels);
    const render::backend::sampler::Sampler sampler =
        render::backend::integrator::SamplerOf(sampling,
                                               {pixel.column, pixel.row}, pass);
    const render::backend::camera::CameraRay ray =
        render::backend::camera::GenerateRay(
            *sampling.camera, {pixel.column, pixel.row},
            render::backend::integrator::DrawCameraSamples(sampler));
    At(paths.samplers, path) = sampler;
    At(paths.rays, path) = {
        .origin = ray.origin,
        .direction = ray.direction.AsVector(),
        .time = ray.time,
        .t_min = ray.t_min,
        .t_max = ray.t_max,
    };
    At(paths.wavelengths, path) =
        render::backend::integrator::DrawWavelengths(sampler);
    At(paths.light, path) = {};
    At(paths.first, path) = {};
    At(paths.throughputs, path) =
        render::backend::spectrum::SampledSpectrum(1.0F);
    At(paths.scatterings, path) = {};
    At(paths.hits.paths, path) = static_cast<PathNumber>(path);
  }
  paths.hits.size = wave.paths();
}

// The direction of `ray`. The ray is a camera ray or one a BSDF drew, so its
// direction is of unit length.
base::math::Directionf<base::math::World> DirectionOf(const Ray& ray)
    [[clang::nonblocking]] {
  return base::math::Directionf<base::math::World>::FromUnit(ray.direction);
}

// The surface that `ray` met at `hit`, as the rendering modules take it.
render::backend::integrator::SurfaceMet SurfaceMetOf(const RenderState& state,
                                                     const Ray& ray,
                                                     const Hit& hit)
    [[clang::nonblocking]] {
  return {
      .origin = ray.origin,
      .direction = DirectionOf(ray),
      .time = ray.time,
      .parameter = hit.parameter,
      .normal = hit.normal,
      .placement = PlacementOf(state.held, hit).reach,
      .base_color = BaseColorOf(state.held, hit),
  };
}

// The ray of `path`, after `bounces` bounces, as the light it meets weighs
// it.
render::backend::integrator::ArrivingPath ArrivingOf(const PathBuffer& paths,
                                                     std::uint32_t path,
                                                     std::uint32_t bounces)
    [[clang::nonblocking]] {
  return {
      .throughput = At(paths.throughputs, path),
      .scattering = At(paths.scatterings, path),
      .wavelengths = At(paths.wavelengths, path),
      .bounces = render::backend::integrator::BounceCount(bounces),
  };
}

// Stage 2: traces the ray of each path that goes on, after `bounces`
// bounces. Queues what each ray meets, in the place of the paths that go
// on. A ray that meets nothing leaves the scene, and adds the light of the
// infinite emitters it sees to its path. A camera ray, of no bounce, that
// meets a surface also keeps the surface as its path's first. Counts the
// rays, as camera rays at no bounce and as bounce rays after.
void IntersectPaths(const RenderState& state, PathBuffer& paths,
                    std::uint32_t bounces) [[clang::nonblocking]] {
  const std::uint32_t going = paths.hits.size;
  paths.hits.size = 0;
  for (std::uint32_t entry = 0; entry < going; ++entry) {
    const std::uint32_t path = At(paths.hits.paths, entry);
    const Ray& ray = At(paths.rays, path);
    const std::optional<Hit> hit =
        Intersect(state.held.top.get(), state.held.placements, ray);
    if (bounces == 0 && hit.has_value()) {
      At(paths.first, path) = render::backend::integrator::FirstSurfaceAt(
          SurfaceMetOf(state, ray, *hit));
    }
    if (hit.has_value()) {
      Push(paths.hits, path, *hit);
    } else {
      render::backend::spectrum::SampledSpectrum& light = At(paths.light, path);
      light = light + render::backend::integrator::EscapedLight(
                          state.held.emitters.View(),
                          ArrivingOf(paths, path, bounces),
                          {.direction = DirectionOf(ray), .time = ray.time},
                          TablesOf(state));
    }
  }
  (bounces == 0 ? paths.traced.camera : paths.traced.bounce) +=
      contract::pass::RayCount(going);
}

// Whether a path goes on from the vertex a stage shades.
enum class PathFate : std::uint8_t {
  // The path ends there. Its BSDF drew no direction, or Russian roulette
  // ended it.
  kEnds,
  // The path goes on, along the ray it holds.
  kGoesOn,
};

// What the emitter that the ray of `path` met at `hit` adds to the path's
// light, after `bounces` bounces.
render::backend::spectrum::SampledSpectrum LightOfEmitter(
    const RenderState& state, const PathBuffer& paths, std::uint32_t path,
    const Hit& hit, std::uint32_t bounces) [[clang::nonblocking]] {
  const Ray& ray = At(paths.rays, path);
  return render::backend::integrator::EmitterLight(
      state.held.emitters.View(), ArrivingOf(paths, path, bounces),
      {
          .emitter = PlacementOf(state.held, hit).emitter,
          .side = hit.side == HitSide::kBack
                      ? render::backend::light::EmitterSide::kBack
                      : render::backend::light::EmitterSide::kFront,
          .normal = hit.normal,
          .origin = ray.origin,
          .direction = DirectionOf(ray),
          .time = ray.time,
          .parameter = hit.parameter,
      },
      TablesOf(state));
}

// Shades the surface that the ray of `path` met at `hit`, after `bounces`
// bounces. Queues the light of a point drawn on a light, with the shadow ray
// that the light waits for. Draws the ray along which the path goes on, if
// it does.
PathFate ShadeSurface(const RenderState& state, PathBuffer& paths,
                      std::uint32_t path, const Hit& hit, std::uint32_t bounces)
    [[clang::nonblocking]] {
  const Ray& ray = At(paths.rays, path);
  render::backend::sampler::Sampler& sampler = At(paths.samplers, path);
  const render::backend::integrator::VertexShading shading =
      render::backend::integrator::ShadeVertex(
          {
              .shaded = render::backend::integrator::ShadedPointAt(
                  SurfaceMetOf(state, ray, hit)),
              .wavelengths = At(paths.wavelengths, path),
              .path =
                  {
                      .throughput = At(paths.throughputs, path),
                      .ratios = render::backend::integrator::RatiosAfter(
                          At(paths.scatterings, path)),
                  },
          },
          sampler, state.held.emitters.View(), TablesOf(state),
          render::backend::integrator::BounceCount(bounces));
  const render::backend::integrator::DirectLight& direct = shading.direct;
  if (!render::backend::integrator::IsBlack(direct.light)) {
    Push(paths.pending, path,
         {.ray = direct.shadow_ray, .light = direct.light});
  }
  const std::optional<render::backend::integrator::Continuation>& next =
      shading.next;
  if (!next.has_value()) {
    return PathFate::kEnds;
  }
  const base::quantity::ShutterFraction time = ray.time;
  At(paths.rays, path) = {
      .origin = next->origin,
      .direction = next->direction.AsVector(),
      .time = time,
  };
  At(paths.throughputs, path) = next->bounce.path.throughput;
  At(paths.scatterings, path) = next->bounce.scattering;
  sampler = render::backend::integrator::NextVertex(sampler);
  return PathFate::kGoesOn;
}

// Stage 3: shades each hit of the wave, after `bounces` bounces.
//
// - A light that a path met adds its light to the path. The path ends
//   there.
// - A surface queues the light of a point drawn on a light. Stage 4 adds
//   that light once it traces the shadow ray. When the path goes on, the
//   surface queues it in the hits' list of paths.
void ShadeHits(const RenderState& state, PathBuffer& paths,
               std::uint32_t bounces) [[clang::nonblocking]] {
  paths.pending.size = 0;
  std::uint32_t going = 0;
  for (std::uint32_t entry = 0; entry < paths.hits.size; ++entry) {
    const std::uint32_t path = At(paths.hits.paths, entry);
    const Hit& hit = At(paths.hits.entries, entry);
    if (std::holds_alternative<contract::prim::LightId>(hit.prim)) {
      render::backend::spectrum::SampledSpectrum& light = At(paths.light, path);
      light = light + LightOfEmitter(state, paths, path, hit, bounces);
    } else if (ShadeSurface(state, paths, path, hit, bounces) ==
               PathFate::kGoesOn) {
      At(paths.hits.paths, going) = static_cast<PathNumber>(path);
      ++going;
    }
  }
  paths.hits.size = going;
}

// Stage 4: traces each shadow ray of the wave, and counts them. When
// nothing blocks the shadow ray, adds the light that waits for it to its
// path.
void TraceShadowRays(const RenderState& state, PathBuffer& paths)
    [[clang::nonblocking]] {
  for (std::uint32_t entry = 0; entry < paths.pending.size; ++entry) {
    const std::uint32_t path = At(paths.pending.paths, entry);
    const PendingLight& pending = At(paths.pending.entries, entry);
    if (!IsOccluded(state.held.top.get(), pending.ray,
                    At(paths.rays, path).time)) {
      render::backend::spectrum::SampledSpectrum& light = At(paths.light, path);
      light = light + pending.light;
    }
  }
  paths.traced.shadow += contract::pass::RayCount(paths.pending.size);
}

// Stage 5: adds the sample of each path of `wave` to its pixel's sums: its
// light, as the observer sees it, and its first surface.
void GatherSamples(const RenderState& state, const Wave& wave,
                   PathBuffer& paths) [[clang::nonblocking]] {
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    At(paths.sums, path % wave.block.pixels)
        .Add(render::backend::integrator::PathSampleOf(
            At(paths.light, path), At(paths.wavelengths, path),
            At(paths.first, path), TablesOf(state)));
  }
}

// Takes the mean of each pixel of `block` into `film`, weighed by the
// samples it kept. Counts the samples the pixels dropped.
void AccumulateBlock(const RenderState& state, PathBuffer& paths,
                     const Block& block, std::span<float> film)
    [[clang::nonblocking]] {
  const BatchInputs& inputs = state.inputs;
  for (std::uint32_t index = 0; index < block.pixels; ++index) {
    const Pixel pixel = PixelOf(block, index);
    const render::backend::integrator::PixelSums& sums = At(paths.sums, index);
    paths.dropped += sums.dropped().Value();
    render::backend::pixel::AccumulatePixel(
        render::backend::pixel::Exposed(sums.Mean(),
                                        inputs.camera.exposure_scale),
        {.before = inputs.counts.before, .batch = sums.samples()},
        contract::film::PixelIndexOf(
            inputs.window,
            base::math::Point2i<base::math::Raster>(pixel.column, pixel.row)),
        inputs.layout, film);
  }
}

// Renders the batch's passes over the pixels of `block`, wave after wave.
// Takes the mean of each pixel into `film`, and counts the samples
// dropped.
void RenderBlock(const RenderState& state, PathBuffer& paths,
                 const Block& block, std::span<float> film)
    [[clang::nonblocking]] {
  const BatchInputs& inputs = state.inputs;
  std::ranges::fill(std::span(paths.sums).first(block.pixels),
                    render::backend::integrator::PixelSums());
  const base::quantity::PassCount passes(kPathsPerWave / block.pixels);
  for (base::quantity::PassIndex pass = inputs.passes.first;
       pass < inputs.passes.end; pass += passes) {
    const Wave wave{
        .block = block,
        .first_pass = pass,
        .passes = std::min(passes, inputs.passes.end - pass),
    };
    StartPaths(state, wave, paths);
    for (std::uint32_t bounces = 0; paths.hits.size > 0; ++bounces) {
      IntersectPaths(state, paths, bounces);
      ShadeHits(state, paths, bounces);
      TraceShadowRays(state, paths);
    }
    GatherSamples(state, wave, paths);
  }
  AccumulateBlock(state, paths, block, film);
}

}  // namespace

void RenderTile(const RenderState& state, PathBuffer& paths,
                const contract::product::PixelWindow& tile,
                std::span<float> film) [[clang::nonblocking]] {
  const std::uint32_t pixels = static_cast<std::uint32_t>(tile.width()) *
                               static_cast<std::uint32_t>(tile.height());
  for (std::uint32_t first = 0; first < pixels; first += kPixelsPerBlock) {
    RenderBlock(state, paths,
                {
                    .tile = tile,
                    .first = first,
                    .pixels = std::min(kPixelsPerBlock, pixels - first),
                },
                film);
  }
}

}  // namespace umbra::device::cpu::internal
