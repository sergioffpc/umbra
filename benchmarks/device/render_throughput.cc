// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases that every kind of device runs.
// benchmarks/device/render_throughput.h says what they measure.

#include "device/render_throughput.h"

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
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"

namespace umbra::device {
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
Image WindowImage(std::int64_t window) {
  const std::array<std::int32_t, 2> resolution = WindowResolution(window);
  return {
      .resolution = resolution,
      .window = {.x_end = resolution.at(0), .y_end = resolution.at(1)},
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

  // Radiance and coverage, RGBA, 4 floats a pixel. VarSource, in
  // include/umbra/device/image.h, says what each var holds.
  std::vector<float> color;
  // The diffuse reflectance of the first hit, RGB, 3 floats a pixel.
  std::vector<float> albedo;
  // The geometric normal of the first hit, 3 floats a pixel.
  std::vector<float> normal;
  // The distance of the first hit along the camera ray, 1 float a pixel.
  std::vector<float> depth;
};

// Renders the product `frame` describes on `device` into `film`, and returns
// the time of Render alone. The render takes its passes from a counter of its
// own and records its batches in `log`.
std::expected<std::chrono::steady_clock::duration, core::Error> TimeRender(
    Device& device, const FrameParameters& frame, HostFilm& film,
    BatchLog& log) {
  PassCounter passes(frame.samples_per_pixel);
  const auto start = std::chrono::steady_clock::now();
  const std::expected<void, core::Error> rendered =
      device.Render(frame, passes, film, log);
  const auto time = std::chrono::steady_clock::now() - start;
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  return time;
}

// The time a configuration renders before its first timed render.
constexpr std::chrono::seconds kWarmUp{1};

// A configuration: its device, its window, its passes and its vars. The
// device holds one scene for the whole process.
using Configuration =
    std::tuple<const Device*, std::int64_t, std::int64_t, std::int64_t>;

// Returns the figures of the configuration `state` runs on `device`. The
// configuration's first run measures them and warms the device up:
//
// 1. A render records its batches.
// 2. A second render, once the film has grown, counts its allocations, as a
//    timed render makes them.
// 3. More renders run until all of them add up to kWarmUp.
//
// The case runs this warm-up itself, not through MinWarmUpTime. A case's
// MinWarmUpTime counts only beside a MinTime of its own, and that MinTime
// would override the suites' --benchmark_min_time. Google Benchmark's warm-up
// flag still adds its own warm-up.
std::expected<RenderFigures, core::Error> MeasureOnce(
    const benchmark::State& state, Device& device, const FrameParameters& frame,
    HostFilm& film) {
  // Never destroyed, like the devices: the figures last the process.
  static auto* const figures = new std::map<Configuration, RenderFigures>();
  const Configuration key = {&device, state.range(kWindow),
                             state.range(kPasses), state.range(kVars)};
  if (const auto found = figures->find(key); found != figures->end()) {
    return found->second;
  }
  std::chrono::steady_clock::duration rendered{};
  BatchLog recorded(frame.samples_per_pixel);
  if (auto time = TimeRender(device, frame, film, recorded); time.has_value()) {
    rendered += *time;
  } else {
    return std::unexpected(time.error());
  }
  BatchLog unrecorded;
  std::int64_t allocations = 0;
  {
    const bench::AllocationCount count;
    if (auto time = TimeRender(device, frame, film, unrecorded);
        time.has_value()) {
      rendered += *time;
    } else {
      return std::unexpected(time.error());
    }
    allocations = count.allocations();
  }
  while (rendered < kWarmUp) {
    if (auto time = TimeRender(device, frame, film, unrecorded);
        time.has_value()) {
      rendered += *time;
    } else {
      return std::unexpected(time.error());
    }
  }
  const RenderFigures measured{
      .batches = recorded.records().size(),
      .allocations = allocations,
  };
  figures->emplace(key, measured);
  return measured;
}

// Converts `time` to seconds, as Google Benchmark takes them.
double Seconds(std::chrono::steady_clock::duration time) {
  return std::chrono::duration<double>(time).count();
}

}  // namespace

std::expected<void, core::Error> CommitScene(Device& device,
                                             RenderedScene scene) {
  if (scene == RenderedScene::kPlane) {
    const fixtures::Scene plane = fixtures::Plane();
    return device.Commit(plane.changes());
  }
  const fixtures::Scene cloud = fixtures::Cloud(kCloudTriangles);
  return device.Commit(cloud.changes());
}

void RenderThroughput(benchmark::State& state, Device& device) {
  const Image image = WindowImage(state.range(kWindow));
  const auto pixels = static_cast<std::size_t>(image.window.width()) *
                      static_cast<std::size_t>(image.window.height());
  RenderBuffers buffers(pixels);
  const std::array all_vars = {
      FilmVar{
          .source = VarSource::kColor, .pixels = buffers.color, .channels = 4},
      FilmVar{.source = VarSource::kAlbedo,
              .pixels = buffers.albedo,
              .channels = 3},
      FilmVar{.source = VarSource::kNormal,
              .pixels = buffers.normal,
              .channels = 3},
      FilmVar{
          .source = VarSource::kDepth, .pixels = buffers.depth, .channels = 1},
  };
  const FrameParameters frame{
      .shutter = {},
      .camera = CameraId{0},
      .image = image,
      .samples_per_pixel = static_cast<std::uint32_t>(state.range(kPasses)),
      .vars = std::span(all_vars).first(
          static_cast<std::size_t>(state.range(kVars))),
  };
  // One film serves every render, and the first render grows it. A render
  // pass makes one film per product, and its first copy grows the film.
  HostFilm film;
  BatchLog unrecorded;

  const std::expected<RenderFigures, core::Error> figures =
      MeasureOnce(state, device, frame, film);
  if (!figures.has_value()) {
    state.SkipWithError(std::string(figures.error().message()));
    return;
  }
  for (auto _ : state) {
    const auto time = TimeRender(device, frame, film, unrecorded);
    if (!time.has_value()) {
      state.SkipWithError(std::string(time.error().message()));
      return;
    }
    state.SetIterationTime(Seconds(*time));
  }

  state.counters["samples"] =
      benchmark::Counter(static_cast<double>(pixels) *
                             static_cast<double>(frame.samples_per_pixel),
                         benchmark::Counter::kIsIterationInvariantRate);
  state.counters["passes"] =
      benchmark::Counter(static_cast<double>(frame.samples_per_pixel));
  state.counters["batches"] =
      benchmark::Counter(static_cast<double>(figures->batches));
  state.counters["allocs_per_batch"] = benchmark::Counter(
      figures->batches > 0 ? static_cast<double>(figures->allocations) /
                                 static_cast<double>(figures->batches)
                           : 0.0);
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

}  // namespace umbra::device
