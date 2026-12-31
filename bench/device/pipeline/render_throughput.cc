// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases that every kind of device runs.
// bench/device/pipeline/render_throughput.h says what they measure.

#include "device/pipeline/render_throughput.h"

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/shared/film/host_film.h"
#include "umbra/shared/pass/batch_log.h"
#include "umbra/shared/pass/image_tile_counter.h"
#include "umbra/shared/pass/ray_counts.h"
#include "umbra/shared/prim/render_data.h"
#include "umbra/shared/product/image.h"

namespace umbra::device::pipeline {
namespace {

// The arguments of a case, in the order RenderThroughputCases names them.
enum Argument : std::uint8_t { kWindow, kPasses, kVars };

// The figures a configuration's first case measures once, outside its timed
// loop. They are the same for every repetition.
struct RenderFigures {
  // The batches the device took.
  std::uint64_t batches = 0;
  // The allocations of one render.
  std::int64_t allocations = 0;
  // The rays the device traced in one render, by kind.
  shared::pass::RayCounts rays;
};

// What the timed renders of a case measured, summed over them.
struct RenderTally {
  // The renders' time.
  std::chrono::steady_clock::duration time{};
  // The device's time on its batches.
  std::chrono::steady_clock::duration busy{};
};

// The resolution a window argument names. 512 is a 512 × 512 square, 1080 a
// 1920 × 1080 frame, and 2160 a 3840 × 2160 frame.
std::array<std::int32_t, 2> WindowResolution(std::int64_t window) {
  switch (window) {
    case 2160:
      return {3840, 2160};
    case 1080:
      return {1920, 1080};
    default:
      return {512, 512};
  }
}

// The image a window argument names. Its data window is the whole image.
shared::product::Image WindowImage(std::int64_t window) {
  const std::array<std::int32_t, 2> resolution = WindowResolution(window);
  return {
      .resolution = resolution,
      .window = {.first = {}, .end = {resolution.at(0), resolution.at(1)}},
  };
}

// The render buffers of a product, one per var. Each holds the image's
// pixels times the var's channels. The vars are RGBA color, RGB albedo, RGB
// normal and depth.
struct RenderBuffers {
  // Buffers for an image of `pixels` pixels, zeroed.
  explicit RenderBuffers(std::size_t pixels)
      : color(4 * pixels),
        albedo(3 * pixels),
        normal(3 * pixels),
        depth(pixels) {}

  // Radiance and coverage, RGBA, 4 floats per pixel. VarSource, in
  // include/umbra/shared/product/image.h, says what each var holds.
  std::vector<float> color;
  // The diffuse reflectance of the first hit, RGB, 3 floats per pixel.
  std::vector<float> albedo;
  // The geometric normal of the first hit, 3 floats per pixel.
  std::vector<float> normal;
  // The distance of the first hit along the camera ray, 1 float per pixel.
  std::vector<float> depth;

  // The four vars, which view the buffers, in the order above.
  [[nodiscard]] std::array<shared::product::FilmVar, 4> Vars() {
    return {
        shared::product::FilmVar{.source = shared::product::VarSource::kColor,
                                 .pixels = color,
                                 .channels = base::quantity::ChannelCount(4)},
        shared::product::FilmVar{.source = shared::product::VarSource::kAlbedo,
                                 .pixels = albedo,
                                 .channels = base::quantity::ChannelCount(3)},
        shared::product::FilmVar{.source = shared::product::VarSource::kNormal,
                                 .pixels = normal,
                                 .channels = base::quantity::ChannelCount(3)},
        shared::product::FilmVar{.source = shared::product::VarSource::kDepth,
                                 .pixels = depth,
                                 .channels = base::quantity::ChannelCount(1)},
    };
  }
};

// The pixels of the data window of `image`.
std::size_t PixelsOf(const shared::product::Image& image) {
  return static_cast<std::size_t>(image.window.width()) *
         static_cast<std::size_t>(image.window.height());
}

// The device of a case, with its film and its log.
struct RenderTarget {
  // The device, which outlives the case.
  Device& device;
  // The film the device renders into. One film serves every render, and the
  // first render grows it, as a render pass's first copy grows its film.
  shared::film::HostFilm& film;
  // The log the device records its batches into. It keeps no record, only its
  // counts.
  shared::pass::BatchLog& log;
};

// Renders the product `frame` describes on the device of `target`, on the
// calling thread, and returns the time of the render alone. The device takes
// its passes from a counter of its own.
std::expected<std::chrono::steady_clock::duration, base::core::Error>
TimeRender(const RenderTarget& target,
           const shared::product::FrameParameters& frame) {
  shared::pass::ImageTileCounter passes(frame.samples_per_pixel);
  passes.ExpectDevices(base::quantity::DeviceCount(1));
  const auto start = std::chrono::steady_clock::now();
  const std::expected<void, base::core::Error> rendered =
      target.device.Render(frame, passes, target.film, target.log);
  const auto time = std::chrono::steady_clock::now() - start;
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  return time;
}

// The time a configuration renders before its first timed render.
constexpr std::chrono::seconds kWarmUp{1};

// A configuration: its device, its window, its passes and its vars. The device
// holds one scene for the whole process.
using Configuration =
    std::tuple<const Device*, std::int64_t, std::int64_t, std::int64_t>;

// Returns the figures of the configuration `state` runs on `target`. The
// configuration's first run measures them and warms the device up:
//
// 1. A first render grows the film, and loads what the device renders with.
// 2. A second render counts its batches and its allocations, as a timed
//    render makes them.
// 3. More renders run until all of them add up to kWarmUp.
//
// The case runs this warm-up itself, not through MinWarmUpTime. A case's
// MinWarmUpTime counts only beside a MinTime of its own, and that MinTime
// would override the suites' --benchmark_min_time. Google Benchmark's warm-up
// flag still adds its own warm-up.
std::expected<RenderFigures, base::core::Error> MeasureOnce(
    const benchmark::State& state, const RenderTarget& target,
    const shared::product::FrameParameters& frame) {
  // Never destroyed, like the device: the figures last the process.
  static auto* const figures = new std::map<Configuration, RenderFigures>();
  const Configuration key = {&target.device, state.range(kWindow),
                             state.range(kPasses), state.range(kVars)};
  if (const auto found = figures->find(key); found != figures->end()) {
    return found->second;
  }
  std::chrono::steady_clock::duration rendered{};
  RenderFigures measured;
  if (auto time = TimeRender(target, frame); time.has_value()) {
    rendered += *time;
  } else {
    return std::unexpected(time.error());
  }
  {
    target.log = shared::pass::BatchLog();
    const bench::AllocationCount count;
    if (auto time = TimeRender(target, frame); time.has_value()) {
      rendered += *time;
    } else {
      return std::unexpected(time.error());
    }
    measured.allocations = count.allocations();
  }
  measured.batches = target.log.batches().Value();
  measured.rays = target.log.rays();
  while (rendered < kWarmUp) {
    if (auto time = TimeRender(target, frame); time.has_value()) {
      rendered += *time;
    } else {
      return std::unexpected(time.error());
    }
  }
  figures->emplace(key, measured);
  return measured;
}

// Converts `time` to seconds, as Google Benchmark takes them.
double Seconds(std::chrono::steady_clock::duration time) {
  return std::chrono::duration<double>(time).count();
}

// Reports the figures of every case: the samples per second, the passes,
// and the batches, the allocations and the rays per second that `figures`
// measured once.
void ReportFigures(benchmark::State& state,
                   const shared::product::FrameParameters& frame,
                   const RenderFigures& figures) {
  const auto pixels = static_cast<double>(PixelsOf(frame.image));
  const auto passes = static_cast<double>(frame.samples_per_pixel.Value());
  state.counters["samples"] = benchmark::Counter(
      pixels * passes, benchmark::Counter::kIsIterationInvariantRate);
  state.counters["passes"] = benchmark::Counter(passes);
  state.counters["batches"] =
      benchmark::Counter(static_cast<double>(figures.batches));
  state.counters["allocs_per_batch"] = benchmark::Counter(
      figures.batches > 0 ? static_cast<double>(figures.allocations) /
                                static_cast<double>(figures.batches)
                          : 0.0);
  const auto rays_per_second = [](shared::pass::RayCount rays) {
    return benchmark::Counter(static_cast<double>(rays.Value()),
                              benchmark::Counter::kIsIterationInvariantRate);
  };
  state.counters["rays"] = rays_per_second(figures.rays.Total());
  state.counters["camera_rays"] = rays_per_second(figures.rays.camera);
  state.counters["bounce_rays"] = rays_per_second(figures.rays.bounce);
  state.counters["shadow_rays"] = rays_per_second(figures.rays.shadow);
}

// Reports what `tally` measured of the timed renders: the device's occupancy,
// and its time waiting, in seconds a render.
void ReportDevice(benchmark::State& state, const RenderTally& tally) {
  const double wall = Seconds(tally.time);
  const double busy = Seconds(tally.busy);
  state.counters["occupancy"] =
      benchmark::Counter(wall > 0.0 ? busy / wall : 0.0);
  state.counters["waiting"] =
      benchmark::Counter(wall - busy, benchmark::Counter::kAvgIterations);
}

}  // namespace

std::expected<void, base::core::Error> CommitScene(Device& device,
                                                   RenderedScene scene) {
  if (scene == RenderedScene::kPlane) {
    const fixtures::Scene plane = fixtures::Plane();
    return device.Commit(plane.changes());
  }
  const fixtures::Scene cloud = fixtures::Cloud(kCloudTriangles);
  return device.Commit(cloud.changes());
}

void RenderThroughput(benchmark::State& state, Device& device) {
  const shared::product::Image image = WindowImage(state.range(kWindow));
  RenderBuffers buffers(PixelsOf(image));
  const std::array all_vars = buffers.Vars();
  const shared::product::FrameParameters frame{
      .shutter = {},
      .camera = shared::prim::CameraId{0},
      .image = image,
      .samples_per_pixel = base::quantity::SampleCount(
          static_cast<std::uint32_t>(state.range(kPasses))),
      .vars = std::span(all_vars).first(
          static_cast<std::size_t>(state.range(kVars))),
  };
  shared::film::HostFilm film;
  shared::pass::BatchLog log;
  const RenderTarget target{.device = device, .film = film, .log = log};

  const std::expected<RenderFigures, base::core::Error> figures =
      MeasureOnce(state, target, frame);
  if (!figures.has_value()) {
    state.SkipWithError(std::string(figures.error().message()));
    return;
  }
  RenderTally tally;
  for (auto _ : state) {
    log = shared::pass::BatchLog();
    const auto time = TimeRender(target, frame);
    if (!time.has_value()) {
      state.SkipWithError(std::string(time.error().message()));
      return;
    }
    state.SetIterationTime(Seconds(*time));
    tally.time += *time;
    tally.busy += log.time();
  }
  ReportFigures(state, frame, *figures);
  ReportDevice(state, tally);
}

void RenderThroughputCases(benchmark::Benchmark* benchmark) {
  // The quick suite renders the preview, 512 × 512 at 16 passes. The full
  // suite adds the 1080p frame and 256 passes.
  const bool full = bench::FullSuite();
  const std::vector<std::int64_t> windows =
      full ? std::vector<std::int64_t>{512, 1080}
           : std::vector<std::int64_t>{512};
  const std::vector<std::int64_t> passes =
      full ? std::vector<std::int64_t>{16, 256} : std::vector<std::int64_t>{16};
  benchmark->ArgNames({"window", "passes", "vars"})
      ->ArgsProduct({windows, passes, {1, 4}})
      ->UseManualTime()
      ->Unit(benchmark::kMillisecond)
      ->Apply(bench::Micro);
}

}  // namespace umbra::device::pipeline
