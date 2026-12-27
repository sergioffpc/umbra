// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The wavefront stages of a CPU device: how one thread takes the paths of an
// image tile from the camera to the film. src/device/cpu/paths.h explains the
// stages, and what each reads and writes.
// src/render/backend/integrator/README.md explains the light that they compute.
//
// How a thread renders an image tile:
//
// 1. RenderImageTile cuts the image tile into blocks of at most kPixelsPerBlock
//    pixels. An image tile of kImageTileSize is one block.
// 2. RenderBlock sets the block's sums to zero. Then it renders the batch's
//    passes in waves. A wave takes as many passes as the buffer has room for.
// 3. Stage 1 starts the wave's paths at the camera. The paths of the first pass
//    come first, one per pixel, then those of the second. So in a block of 256
//    pixels, paths 3, 259 and 515 are three samples of pixel 3.
// 4. Stages 2 to 4 run once per bounce, until no path goes on:
//    a. Stage 2 traces the ray of each path that goes on. The camera rays go in
//       packets of 4 × 2 pixels, and the others one by one. A ray that meets
//       nothing adds the light of the domes and distant lights, and its path
//       ends.
//    b. Stage 3 shades what the rays met. A light adds its light, and the path
//       ends. A surface draws a point on a light, and queues the shadow ray
//       toward it. It also draws the ray along which the path goes on, if it
//       does. With a guiding field, the BSDF and the field draw that ray
//       together (include/umbra/render/backend/integrator/guided_bsdf.h).
//    c. Stage 4 traces the shadow rays. The light of each one that nothing
//       blocks adds to its path.
// 5. Stage 5 adds the sample of each path to the sums of its pixel: its light,
//    and what its camera ray met first. The sums drop a sample that is not
//    finite (include/umbra/render/backend/integrator/pixel_sums.h).
// 6. After the last wave, the mean of each pixel goes into the device film,
//    scaled by the camera's exposure. It counts by the number of samples that
//    the pixel kept.
//
// The thread also counts the rays that it traces, by kind, and the samples that
// it drops. In a learning render, each path also keeps a record of its first
// bounces, and stage 5 turns them into light samples
// (src/device/cpu/learning.h).
//
// The order of the samples. A pixel adds its samples in the order of their
// passes, whatever the image tiles and the waves. Floats round, and a sum
// depends on the order in which its terms are added. So the same order gives
// the same image at any size of image tile.

#include "stages.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <variant>

#include "held.h"
#include "learning.h"
#include "paths.h"
#include "render.h"
#include "trace.h"
#include "umbra/base/bridge/embree/conversions.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/density/sampled_density.h"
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

// The pixels a thread renders at once: some of an image tile's pixels, in the
// order of PixelOf.
struct Block {
  // The image tile the pixels belong to.
  contract::product::PixelWindow image_tile;
  // The first pixel, counted in the image tile's order.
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

// The pixels of a packet of camera rays, across and down.
constexpr std::int32_t kPacketWidth = 4;
// See kPacketWidth.
constexpr std::int32_t kPacketHeight = 2;
static_assert(kPacketWidth * kPacketHeight == base::bridge::embree::kPacketRays,
              "a packet holds a ray of each of its pixels");

// The pixel at `position` in `block`, counted from the block's first pixel.
//
// An image tile's order takes two rows at a time, in packets of 4 × 2 pixels
// from left to right, each packet row by row:
//
//   0 1 2 3   8  9 10 11
//   4 5 6 7  12 13 14 15
//
// So each 8 consecutive pixels are neighbors, and their camera rays make a
// packet. Two kinds of pixels are taken row by row instead: those of an image
// tile whose width is no multiple of 4, and the last row of an odd height.
Pixel PixelOf(const Block& block, std::uint32_t position)
    [[clang::nonblocking]] {
  const auto along = static_cast<std::int32_t>(block.first + position);
  const std::int32_t width = block.image_tile.width();
  const std::int32_t pixels_per_pair = kPacketHeight * width;
  // The first row of the pair that holds the pixel.
  const std::int32_t top = kPacketHeight * (along / pixels_per_pair);
  if (width % kPacketWidth == 0 && top + 1 < block.image_tile.height()) {
    constexpr auto kPixels =
        static_cast<std::int32_t>(base::bridge::embree::kPacketRays);
    const std::int32_t packet = (along % pixels_per_pair) / kPixels;
    const std::int32_t lane = along % kPixels;
    return {
        .column = block.image_tile.first.x() + (kPacketWidth * packet) +
                  (lane % kPacketWidth),
        .row = block.image_tile.first.y() + top + (lane / kPacketWidth),
    };
  }
  return {
      .column = block.image_tile.first.x() + (along % width),
      .row = block.image_tile.first.y() + (along / width),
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

// What a vertex reads of the scene of `state`: the lights, the spectral tables
// and the frame's guiding field, if the device holds one.
render::backend::integrator::ShadingScene SceneOf(const RenderState& state)
    [[clang::nonblocking]] {
  return {
      .lights = state.held.emitters.View(),
      .tables = &TablesOf(state),
      .field = state.inputs.field.has_value() ? &*state.inputs.field : nullptr,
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

// Records what the ray of `path` met, after `bounces` bounces. A hit is
// queued. The surface that a camera ray, of no bounce, met is also kept as its
// path's first. A ray that met nothing leaves the scene, and adds the light of
// the infinite emitters it sees to its path.
void RecordMet(const RenderState& state, PathBuffer& paths, std::uint32_t path,
               std::uint32_t bounces, const std::optional<Hit>& hit)
    [[clang::nonblocking]] {
  const Ray& ray = At(paths.rays, path);
  if (hit.has_value()) {
    if (bounces == 0) {
      At(paths.first, path) = render::backend::integrator::FirstSurfaceAt(
          SurfaceMetOf(state, ray, *hit));
    }
    Push(paths.hits, path, *hit);
    return;
  }
  render::backend::spectrum::SampledSpectrum& light = At(paths.light, path);
  light =
      light + render::backend::integrator::EscapedLight(
                  state.held.emitters.View(), ArrivingOf(paths, path, bounces),
                  {.direction = DirectionOf(ray), .time = ray.time},
                  TablesOf(state));
}

// Gives the record of the bounce before the ray of `path`, traced after
// `bounces` bounces, its distance: how far the ray went to `hit`, or
// infinity when it met nothing. Only the path's last record waits for it.
void KeepDistance(BounceRecords* UMBRA_NULLABLE records, std::uint32_t path,
                  std::uint32_t bounces, const std::optional<Hit>& hit)
    [[clang::nonblocking]] {
  if (records == nullptr || At(records->recorded, path) != bounces) {
    return;
  }
  At(At(records->bounces, path), bounces - 1).distance =
      base::quantity::Meters<float>(
          hit.has_value() ? hit->parameter.Value()
                          : std::numeric_limits<float>::infinity());
}

// Keeps a record of the bounce of `path` after `bounces` bounces, which drew
// the ray that the path now holds, unless the path has its most records. Does
// nothing outside a learning render, where `records` is null.
void KeepBounce(BounceRecords* UMBRA_NULLABLE records, const PathBuffer& paths,
                std::uint32_t path, std::uint32_t bounces)
    [[clang::nonblocking]] {
  if (records == nullptr || bounces >= contract::pass::kMostSampledBounces) {
    return;
  }
  const Ray& ray = At(paths.rays, path);
  const float density = At(paths.scatterings, path)
                            .density.Visit(
                                [](const auto& drawn) [[clang::nonblocking]] {
                                  return drawn.Mean().Value();
                                },
                                [](render::backend::density::Delta /*delta*/)
                                    [[clang::nonblocking]] { return 0.0F; });
  At(At(records->bounces, path), bounces) = {
      .position = ray.origin,
      .direction = ray.direction,
      .density = density,
      .distance = {},
      .throughput = At(paths.throughputs, path),
      .light = {},
  };
  At(records->recorded, path) = static_cast<std::uint8_t>(bounces + 1);
}

// Keeps in the record of the bounce after `bounces` bounces of each path
// that goes on the light that the path has so far, once the shadow rays of
// that bounce are traced. Does nothing where `records` is null.
void KeepLight(BounceRecords* UMBRA_NULLABLE records, const PathBuffer& paths,
               std::uint32_t bounces) [[clang::nonblocking]] {
  if (records == nullptr) {
    return;
  }
  for (std::uint32_t entry = 0; entry < paths.hits.size; ++entry) {
    const std::uint32_t path = At(paths.hits.paths, entry);
    if (At(records->recorded, path) == bounces + 1) {
      At(At(records->bounces, path), bounces).light = At(paths.light, path);
    }
  }
}

// The light that came back along the direction of `record`, in a path whose
// light ended as `light`: the mean over the wavelengths whose throughput is
// above 0 of what the path gained after the record, over that throughput. It
// is not finite when no wavelength counts.
float LightAfter(const BounceRecord& record,
                 const render::backend::spectrum::SampledSpectrum& light)
    [[clang::nonblocking]] {
  float sum = 0.0F;
  float counted = 0.0F;
  for (std::size_t lane = 0; lane < light.Lanes().size(); ++lane) {
    const float throughput = record.throughput.Lanes().at(lane);
    if (throughput > 0.0F) {
      sum +=
          (light.Lanes().at(lane) - record.light.Lanes().at(lane)) / throughput;
      counted += 1.0F;
    }
  }
  return counted > 0.0F ? std::max(sum / counted, 0.0F)
                        : std::numeric_limits<float>::quiet_NaN();
}

// Turns the records of `path`, whose light ended as `light`, into light
// samples, after the `kept` samples of the wave. A record whose numbers break
// the rules of a light sample gives none. Returns the samples of the wave
// kept so far.
std::size_t KeepSamplesOf(
    BounceRecords& records, std::uint32_t path,
    const render::backend::spectrum::SampledSpectrum& light, std::size_t kept)
    [[clang::nonblocking]] {
  const std::span<const BounceRecord> bounces =
      std::span<const BounceRecord>(At(records.bounces, path))
          .first(At(records.recorded, path));
  for (const BounceRecord& record : bounces) {
    const contract::pass::LightSample sample{
        .position = record.position,
        .direction = record.direction,
        .light = LightAfter(record, light),
        .density = record.density,
        .distance = record.distance,
    };
    if (contract::pass::IsLightSample(sample)) {
      At(records.samples, kept) = sample;
      ++kept;
    }
  }
  return kept;
}

// Stage 5 of a learning render: turns the records of each path of `wave`
// into light samples, and puts them into the render's output, with one atomic
// add for the wave. Does nothing outside a learning render, where `records`
// is null.
void KeepSamples(const RenderState& state, const Wave& wave,
                 const PathBuffer& paths, BounceRecords* UMBRA_NULLABLE records)
    [[clang::nonblocking]] {
  if (records == nullptr) {
    return;
  }
  std::size_t kept = 0;
  for (std::uint32_t path = 0; path < wave.paths(); ++path) {
    kept = KeepSamplesOf(*records, path, At(paths.light, path), kept);
  }
  LearningOutput& output = *state.inputs.learning;
  const std::size_t first = output.taken.fetch_add(kept);
  UMBRA_ASSERT(first + kept <= output.samples.size(),
               "TraceToLearn makes room for kMostSampledBounces samples of "
               "every path");
  std::ranges::copy(std::span(records->samples).first(kept),
                    output.samples.subspan(first, kept).begin());
}

// Stage 2, at no bounce: traces the camera ray of each of the wave's paths,
// in packets of neighboring pixels, and records what each met. Counts the
// rays.
//
// StartPaths queued every path in order. So the paths of a packet follow one
// another, and so do their rays.
void IntersectCameraRays(const RenderState& state, PathBuffer& paths)
    [[clang::nonblocking]] {
  const std::uint32_t started = paths.hits.size;
  UMBRA_DEBUG_ASSERT(
      started == 0 || At(paths.hits.paths, started - 1) == started - 1,
      "StartPaths queues path i as entry i");
  paths.hits.size = 0;
  for (std::uint32_t first = 0; first < started;
       first += base::bridge::embree::kPacketRays) {
    const std::span<const Ray> rays =
        std::span<const Ray>(paths.rays)
            .subspan(first, std::min(base::bridge::embree::kPacketRays,
                                     started - first));
    const PacketHits hits =
        IntersectPacket(state.held.top.get(), state.held.placements, rays);
    std::uint32_t path = first;
    for (const std::optional<Hit>& hit : std::span(hits).first(rays.size())) {
      RecordMet(state, paths, path, 0, hit);
      ++path;
    }
  }
  paths.traced.camera += contract::pass::RayCount(started);
}

// Stage 2, after `bounces` bounces, at least one: traces the ray of each path
// that goes on, one by one, and records what each met. The hits take the
// place of the paths that go on. Counts the rays.
void IntersectBounceRays(const RenderState& state, PathBuffer& paths,
                         BounceRecords* UMBRA_NULLABLE records,
                         std::uint32_t bounces) [[clang::nonblocking]] {
  const std::uint32_t going = paths.hits.size;
  paths.hits.size = 0;
  for (std::uint32_t entry = 0; entry < going; ++entry) {
    const std::uint32_t path = At(paths.hits.paths, entry);
    const std::optional<Hit> hit = Intersect(
        state.held.top.get(), state.held.placements, At(paths.rays, path));
    KeepDistance(records, path, bounces, hit);
    RecordMet(state, paths, path, bounces, hit);
  }
  paths.traced.bounce += contract::pass::RayCount(going);
}

// Stage 2: traces the ray of each path that goes on, after `bounces`
// bounces. The rays are camera rays at no bounce, and bounce rays after.
void IntersectPaths(const RenderState& state, PathBuffer& paths,
                    BounceRecords* UMBRA_NULLABLE records,
                    std::uint32_t bounces) [[clang::nonblocking]] {
  if (bounces == 0) {
    IntersectCameraRays(state, paths);
  } else {
    IntersectBounceRays(state, paths, records, bounces);
  }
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
          sampler, SceneOf(state),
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
               BounceRecords* UMBRA_NULLABLE records, std::uint32_t bounces)
    [[clang::nonblocking]] {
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
      KeepBounce(records, paths, path, bounces);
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
                 BounceRecords* UMBRA_NULLABLE records, const Block& block,
                 std::span<float> film) [[clang::nonblocking]] {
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
    if (records != nullptr) {
      std::ranges::fill(records->recorded, std::uint8_t{0});
    }
    for (std::uint32_t bounces = 0; paths.hits.size > 0; ++bounces) {
      IntersectPaths(state, paths, records, bounces);
      ShadeHits(state, paths, records, bounces);
      TraceShadowRays(state, paths);
      KeepLight(records, paths, bounces);
    }
    GatherSamples(state, wave, paths);
    KeepSamples(state, wave, paths, records);
  }
  AccumulateBlock(state, paths, block, film);
}

}  // namespace

void RenderImageTile(const RenderState& state, PathBuffer& paths,
                     BounceRecords* UMBRA_NULLABLE records,
                     const contract::product::PixelWindow& image_tile,
                     std::span<float> film) [[clang::nonblocking]] {
  const std::uint32_t pixels = static_cast<std::uint32_t>(image_tile.width()) *
                               static_cast<std::uint32_t>(image_tile.height());
  for (std::uint32_t first = 0; first < pixels; first += kPixelsPerBlock) {
    RenderBlock(state, paths, records,
                {
                    .image_tile = image_tile,
                    .first = first,
                    .pixels = std::min(kPixelsPerBlock, pixels - first),
                },
                film);
  }
}

}  // namespace umbra::device::cpu::internal
