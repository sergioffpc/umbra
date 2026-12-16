// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stages of a CPU device over a tile. See src/device/cpu/paths.h for what
// each stage reads and writes, and include/umbra/integrator/direct_light.h for
// the light they compute.
//
// How:
//
// 1. RenderTile cuts the tile into blocks of at most kPixelsPerBlock pixels. A
//    tile of kTileSize is one block.
// 2. RenderBlock clears the block's sums. It then renders the batch's passes in
//    waves, as many passes a wave as the buffer has room for.
// 3. A wave runs the five stages, one after another, over all of its paths. Its
//    path i is the sample of pixel i modulo the block's pixels.
// 4. After the last wave, each pixel's mean goes into the film.
//
// A pixel adds its samples in the order of their passes, whatever the tiles and
// the waves. So the image is the same at any size of tile.

#include "stages.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "held.h"
#include "paths.h"
#include "render.h"
#include "trace.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/safety.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/integrator/direct_light.h"
#include "umbra/integrator/pixel_sums.h"
#include "umbra/light/emitter.h"
#include "umbra/math/direction.h"
#include "umbra/math/ray.h"
#include "umbra/math/reach.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/observer.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

namespace umbra::device::cpu::internal {
namespace {

// The pixels a thread renders at once: some of a tile's, row by row.
struct Block {
  // The tile they are of.
  device::PixelWindow tile;
  // The first of them, counted along the rows of the tile.
  std::uint32_t first = 0;
  // How many there are, at most kPixelsPerBlock.
  std::uint32_t pixels = 0;
};

// The passes one wave renders, over the pixels of a block.
struct Wave {
  // The pixels.
  Block block;
  // The first pass, and how many.
  std::uint32_t first_pass = 0;
  // See first_pass.
  std::uint32_t passes = 0;

  // Its paths, at most kPathsPerWave.
  [[nodiscard]] std::uint32_t paths() const [[clang::nonblocking]] {
    return block.pixels * passes;
  }
};

// A pixel of the image, by its column and its row.
struct Pixel {
  std::int32_t column = 0;
  std::int32_t row = 0;
};

// The pixel `index` of `block`.
Pixel PixelOf(const Block& block, std::uint32_t index) [[clang::nonblocking]] {
  const auto along = static_cast<std::int32_t>(block.first + index);
  const std::int32_t width = block.tile.width();
  return {
      .column = block.tile.x_min + (along % width),
      .row = block.tile.y_min + (along / width),
  };
}

// The tables of `state` that turn colors into spectra and back.
const spectrum::SpectralTables& TablesOf(const RenderState& state)
    [[clang::nonblocking]] {
  const spectrum::SpectralTables* UMBRA_NULLABLE const tables =
      state.film.spectral_tables.get();
  UMBRA_ASSERT(tables != nullptr,
               "StartProduct makes the tables before any batch");
  return *tables;
}

// What the batch's pixels are sampled with.
integrator::PixelSampling SamplingOf(const RenderState& state)
    [[clang::nonblocking]] {
  return {
      .camera = &state.inputs.camera,
      .sampler_cache = state.film.sampler_cache.data(),
      .spectral_tables = &TablesOf(state),
      .frame = state.inputs.frame,
      .passes = state.inputs.passes,
  };
}

// Stage 1: starts each path of `wave`, with its sampler, its camera ray and its
// wavelengths, and no light.
void StartPaths(const RenderState& state, const Wave& wave, PathBuffer& paths)
    [[clang::nonblocking]] {
  const integrator::PixelSampling sampling = SamplingOf(state);
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    const Pixel pixel = PixelOf(wave.block, path % wave.block.pixels);
    const std::uint32_t pass = wave.first_pass + (path / wave.block.pixels);
    const sampling::Sampler sampler =
        integrator::SamplerOf(sampling, pixel.column, pixel.row, pass);
    const camera::CameraRay ray =
        camera::GenerateRay(*sampling.camera, pixel.column, pixel.row,
                            integrator::DrawCameraSamples(sampler));
    At(paths.samplers, path) = sampler;
    At(paths.rays, path) = {
        .origin = ray.origin,
        .direction = ray.direction.AsVector(),
        .time = ray.time,
        .t_min = ray.t_min,
        .t_max = ray.t_max,
    };
    At(paths.wavelengths, path) = integrator::DrawWavelengths(sampler);
    At(paths.light, path) = {};
  }
}

// The direction of `ray`, a camera ray, whose direction is of unit length.
math::Directionf<math::World> DirectionOf(const Ray& ray)
    [[clang::nonblocking]] {
  return math::Directionf<math::World>::FromUnit(ray.direction);
}

// Stage 2: traces the camera ray of each path of `wave`. Queues what each ray
// meets, and adds its distance, normal and base color to its pixel's sums.
void IntersectPaths(const RenderState& state, const Wave& wave,
                    PathBuffer& paths) [[clang::nonblocking]] {
  paths.hits.size = 0;
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    const Ray& ray = At(paths.rays, path);
    integrator::PixelSums& sums = At(paths.sums, path % wave.block.pixels);
    const std::optional<Hit> hit =
        Intersect(state.held.top.get(), state.held.placements, ray);
    if (!hit.has_value()) {
      sums.AddMiss();
      continue;
    }
    sums.AddHit(math::DistanceAlong(DirectionOf(ray), hit->parameter),
                hit->normal, BaseColorOf(state.held, *hit));
    Push(paths.hits, path, *hit);
  }
}

// The light that the emitter `hit` met sends back along `ray`, at
// `wavelengths`; none from the side that does not emit.
spectrum::SampledSpectrum LightMet(const RenderState& state, const Ray& ray,
                                   const Hit& hit,
                                   const spectrum::PathWavelengths& wavelengths)
    [[clang::nonblocking]] {
  if (hit.side == HitSide::kBack) {
    return {};
  }
  return light::EmissionOf(
      state.held.emitters.View(),
      {
          .emitter = PlacementOf(state.held, hit).emitter,
          .time = ray.time,
          .departure = {.normal = hit.normal, .toward = -DirectionOf(ray)},
      },
      wavelengths, TablesOf(state));
}

// The point of the surface that `ray` met at `hit`, as its light is sampled.
integrator::ShadedPoint ShadedPointOf(const RenderState& state, const Ray& ray,
                                      const Hit& hit) [[clang::nonblocking]] {
  const math::Vectorf<math::World> step = hit.parameter * ray.direction;
  // The numbers that placed the point are those of the instance, and those of
  // the ray: its origin, and the step along it.
  const math::Reach reach = PlacementOf(state.held, hit).reach +
                            math::Reach(ray.origin) +
                            math::Reach(math::Pointf<math::World>() + step);
  return {
      .surface =
          {
              .point = ray.origin + step,
              .normal = hit.normal,
              .reach = reach,
          },
      .outgoing = -DirectionOf(ray),
      .base_color = BaseColorOf(state.held, hit),
      .time = ray.time,
  };
}

// Stage 3: shades each hit of the wave. A light that a path met adds what it
// emits to the path. A surface draws a point on a light, and queues the light
// that comes from there, with the shadow ray it waits for.
void ShadeHits(const RenderState& state, PathBuffer& paths)
    [[clang::nonblocking]] {
  const light::EmitterTable emitters = state.held.emitters.View();
  paths.pending.size = 0;
  for (std::uint32_t entry = 0; entry < paths.hits.size; ++entry) {
    const std::uint32_t path = At(paths.hits.paths, entry);
    const Hit& hit = At(paths.hits.entries, entry);
    const Ray& ray = At(paths.rays, path);
    const spectrum::PathWavelengths& wavelengths = At(paths.wavelengths, path);
    if (hit.kind == HitKind::kLight) {
      At(paths.light, path) = LightMet(state, ray, hit, wavelengths);
      continue;
    }
    const integrator::DirectLight direct = integrator::SampleDirectLight(
        ShadedPointOf(state, ray, hit), wavelengths,
        integrator::DrawLightUniforms(At(paths.samplers, path)), emitters,
        TablesOf(state));
    if (!integrator::IsBlack(direct.light)) {
      Push(paths.pending, path,
           {.ray = direct.shadow_ray, .light = direct.light});
    }
  }
}

// Stage 4: traces each shadow ray of the wave. Adds the light that waits for it
// to its path when nothing blocks it.
void TraceShadowRays(const RenderState& state, PathBuffer& paths)
    [[clang::nonblocking]] {
  for (std::uint32_t entry = 0; entry < paths.pending.size; ++entry) {
    const std::uint32_t path = At(paths.pending.paths, entry);
    const PendingLight& pending = At(paths.pending.entries, entry);
    if (!IsOccluded(state.held.top.get(), pending.ray,
                    At(paths.rays, path).time)) {
      spectrum::SampledSpectrum& light = At(paths.light, path);
      light = light + pending.light;
    }
  }
}

// Stage 5: adds the light of each path of `wave`, as the observer sees it, to
// its pixel's sums.
void GatherLight(const RenderState& state, const Wave& wave, PathBuffer& paths)
    [[clang::nonblocking]] {
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    At(paths.sums, path % wave.block.pixels)
        .AddLight(spectrum::ToXyz(At(paths.light, path),
                                  At(paths.wavelengths, path),
                                  TablesOf(state)));
  }
}

// Renders the batch's passes over the pixels of `block`, wave after wave, and
// takes the mean of each pixel into `film`.
void RenderBlock(const RenderState& state, PathBuffer& paths,
                 const Block& block, std::span<float> film)
    [[clang::nonblocking]] {
  const BatchInputs& inputs = state.inputs;
  std::ranges::fill(std::span(paths.sums).first(block.pixels),
                    integrator::PixelSums());
  const std::uint32_t passes = kPathsPerWave / block.pixels;
  for (std::uint32_t pass = inputs.passes.first; pass < inputs.passes.end;
       pass += passes) {
    const Wave wave{
        .block = block,
        .first_pass = pass,
        .passes = std::min(passes, inputs.passes.end - pass),
    };
    StartPaths(state, wave, paths);
    IntersectPaths(state, wave, paths);
    ShadeHits(state, paths);
    TraceShadowRays(state, paths);
    GatherLight(state, wave, paths);
  }
  for (std::uint32_t index = 0; index < block.pixels; ++index) {
    const Pixel pixel = PixelOf(block, index);
    film::AccumulatePixel(
        At(paths.sums, index).MeanOver(inputs.passes.size()), inputs.counts,
        device::PixelIndex(inputs.window, pixel.column, pixel.row),
        inputs.layout, film);
  }
}

}  // namespace

void RenderTile(const RenderState& state, PathBuffer& paths,
                const device::PixelWindow& tile, std::span<float> film)
    [[clang::nonblocking]] {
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
