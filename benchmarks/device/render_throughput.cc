// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases of every kind of device: see
// benchmarks/device/render_throughput.h.

#include "device/render_throughput.h"

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <span>
#include <string>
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
enum Argument : std::uint8_t { kWindow, kPasses, kVars, kDisplay };

// What a configuration's first case measured once, outside its timed loop:
// it is the same for every repetition.
struct RenderFigures {
  // The batches the device took.
  std::uint64_t batches = 0;
  // The allocations of one render.
  std::int64_t allocations = 0;
};

// The image a window argument names: 512 a 512 × 512 square, 1080 a 1920 ×
// 1080 frame.
Image WindowImage(std::int64_t window) {
  const std::array<std::int32_t, 2> resolution =
      window == 1080 ? std::array<std::int32_t, 2>{1920, 1080}
                     : std::array<std::int32_t, 2>{512, 512};
  return {
      .resolution = resolution,
      .window = {.x_end = resolution.at(0), .y_end = resolution.at(1)},
  };
}

// The render buffers of a product, one per var, each as large as the
// image's pixels times its channels: RGBA color, RGB albedo and normal, and
// depth.
struct RenderBuffers {
  // Buffers for an image of `pixels` pixels, zeroed.
  explicit RenderBuffers(std::size_t pixels)
      : color(4 * pixels),
        albedo(3 * pixels),
        normal(3 * pixels),
        depth(pixels) {}

  // Radiance and coverage, RGBA, 4 floats a pixel (VarSource, in
  // include/umbra/device/image.h, says what each var holds).
  std::vector<float> color;
  // The diffuse reflectance of the first hit, RGB, 3 floats a pixel.
  std::vector<float> albedo;
  // Its geometric normal, 3 floats a pixel.
  std::vector<float> normal;
  // Its distance along the camera ray, 1 float a pixel.
  std::vector<float> depth;
};

// Renders the product `frame` describes on `device` into `film`, with a
// counter of its own, and returns the time of Render alone.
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

// The figures of the configuration `state` runs, keyed by its family's
// name (the scene) and its arguments, measured at its first run, which
// also warms it up: a render that records its batches, then, once the
// film has grown, one whose allocations are counted, as a timed render
// makes them, then more until they have rendered for kWarmUp. The warm-up
// is the case's own, and Google Benchmark's flag adds to it, since a case's
// MinWarmUpTime counts only beside a MinTime of its own, which would
// override the suites' --benchmark_min_time.
std::expected<RenderFigures, core::Error> MeasureOnce(
    const benchmark::State& state, Device& device, const FrameParameters& frame,
    HostFilm& film) {
  // Never destroyed, as the devices are not: the figures last the process.
  static auto* const figures = new std::map<std::string, RenderFigures>();
  const std::string key = std::format(
      "{}/{}/{}/{}/{}", state.name(), state.range(kWindow),
      state.range(kPasses), state.range(kVars), state.range(kDisplay));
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

// Seconds, as Google Benchmark takes them.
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
  const bool display = state.range(kDisplay) != 0;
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
  const FrameParameters plain{
      .shutter = {},
      .camera = CameraId{0},
      .image = image,
      .samples_per_pixel = static_cast<std::uint32_t>(state.range(kPasses)),
      .vars = std::span(all_vars).first(
          static_cast<std::size_t>(state.range(kVars))),
  };
  FrameParameters shown = plain;
  shown.mirroring = FilmMirroring::kEveryBatch;
  const FrameParameters& frame = display ? shown : plain;
  // One film for every render, grown by the first: a render pass makes
  // one per product, which its first copy grows, outside Render's time.
  HostFilm film;
  BatchLog unrecorded;

  const std::expected<RenderFigures, core::Error> figures =
      MeasureOnce(state, device, frame, film);
  if (!figures.has_value()) {
    state.SkipWithError(std::string(figures.error().message()));
    return;
  }
  std::chrono::steady_clock::duration shown_time{};
  std::chrono::steady_clock::duration plain_time{};
  for (auto _ : state) {
    if (display) {
      const auto time = TimeRender(device, plain, film, unrecorded);
      if (!time.has_value()) {
        state.SkipWithError(std::string(time.error().message()));
        return;
      }
      plain_time += *time;
    }
    const auto time = TimeRender(device, frame, film, unrecorded);
    if (!time.has_value()) {
      state.SkipWithError(std::string(time.error().message()));
      return;
    }
    shown_time += *time;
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
  if (display && plain_time.count() > 0) {
    state.counters["display_overhead"] = benchmark::Counter(
        100.0 * ((Seconds(shown_time) / Seconds(plain_time)) - 1.0));
  }
}

void RenderThroughputCases(benchmark::Benchmark* benchmark) {
  // The quick suite renders the preview, 512 × 512 at 16 passes; the full
  // one adds the 1080p frame and 256 passes. A display at 16 passes only:
  // what it costs is one copy of the film per batch, whose share of a
  // batch's time does not depend on how many batches follow, while each of
  // its cases renders twice per iteration.
  const bool full = bench::FullSuite();
  const std::vector<std::int64_t> windows =
      full ? std::vector<std::int64_t>{512, 1080}
           : std::vector<std::int64_t>{512};
  const std::vector<std::int64_t> passes =
      full ? std::vector<std::int64_t>{16, 256} : std::vector<std::int64_t>{16};
  benchmark->ArgNames({"window", "passes", "vars", "display"})
      ->ArgsProduct({windows, passes, {1, 4}, {0}})
      ->ArgsProduct({windows, {16}, {1, 4}, {1}})
      ->UseManualTime()
      ->Unit(benchmark::kMillisecond)
      ->Apply(bench::Micro);
}

}  // namespace umbra::device
