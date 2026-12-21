// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render throughput cases that every kind of device runs, alone or
// with others. benchmarks/device/pipeline/render_throughput.h says what they
// measure.

#include "device/pipeline/render_throughput.h"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/device_threads.h"

namespace umbra::device::pipeline {
namespace {

// The arguments of a case, in the order RenderThroughputCases names them.
enum Argument : std::uint8_t { kWindow, kPasses, kVars };

// The figures a configuration's first case measures once, outside its timed
// loop. They are the same for every repetition.
struct RenderFigures {
  // The batches the devices took, summed.
  std::uint64_t batches = 0;
  // The allocations of one render.
  std::int64_t allocations = 0;
  // The rays the devices traced in one render, by kind, summed.
  contract::pass::RayCounts rays;
};

// What the timed renders of a case measured, summed over them.
struct RenderTally {
  // The renders' time, from the first device's start to the last device's
  // return.
  std::chrono::steady_clock::duration time{};
  // Each device's time on its batches, in the devices' order.
  std::vector<std::chrono::steady_clock::duration> busy;
  // Each device's passes, in the devices' order.
  std::vector<std::uint64_t> passes;

  // Adds a render of `time`, whose devices kept `logs`.
  void Add(std::chrono::steady_clock::duration render,
           std::span<const contract::pass::BatchLog> logs) {
    busy.resize(logs.size());
    passes.resize(logs.size());
    time += render;
    for (std::size_t index = 0; index < logs.size(); ++index) {
      busy.at(index) += logs[index].time();
      passes.at(index) += logs[index].passes().Value();
    }
  }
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
contract::product::Image WindowImage(std::int64_t window) {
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
  // include/umbra/contract/product/image.h, says what each var holds.
  std::vector<float> color;
  // The diffuse reflectance of the first hit, RGB, 3 floats per pixel.
  std::vector<float> albedo;
  // The geometric normal of the first hit, 3 floats per pixel.
  std::vector<float> normal;
  // The distance of the first hit along the camera ray, 1 float per pixel.
  std::vector<float> depth;

  // The four vars, which view the buffers, in the order above.
  [[nodiscard]] std::array<contract::product::FilmVar, 4> Vars() {
    return {
        contract::product::FilmVar{
            .source = contract::product::VarSource::kColor,
            .pixels = color,
            .channels = base::quantity::ChannelCount(4)},
        contract::product::FilmVar{
            .source = contract::product::VarSource::kAlbedo,
            .pixels = albedo,
            .channels = base::quantity::ChannelCount(3)},
        contract::product::FilmVar{
            .source = contract::product::VarSource::kNormal,
            .pixels = normal,
            .channels = base::quantity::ChannelCount(3)},
        contract::product::FilmVar{
            .source = contract::product::VarSource::kDepth,
            .pixels = depth,
            .channels = base::quantity::ChannelCount(1)},
    };
  }
};

// The pixels of the data window of `image`.
std::size_t PixelsOf(const contract::product::Image& image) {
  return static_cast<std::size_t>(image.window.width()) *
         static_cast<std::size_t>(image.window.height());
}

// The devices of a case, with a film and a log for each, in the devices'
// order.
struct RenderTargets {
  // The devices, which outlive the case.
  std::span<Device* const> devices;
  // The film each device renders into. One film serves every render, and
  // the first render grows it, as a render pass's first copy grows its film.
  std::span<contract::film::HostFilm> films;
  // The log each device records its batches into.
  std::span<contract::pass::BatchLog> logs;
};

// Renders the product `frame` describes on the devices of `targets`, and
// returns the time of the render alone. The devices take their passes from
// one counter of their own. A device alone renders on the calling thread.
// Several devices render each on a host thread of its own, as a render
// node's do (include/umbra/device/pipeline/device_threads.h).
std::expected<std::chrono::steady_clock::duration, base::core::Error>
TimeRender(const RenderTargets& targets,
           const contract::product::FrameParameters& frame) {
  contract::pass::PassCounter passes(frame.samples_per_pixel);
  passes.ExpectDevices(base::quantity::DeviceCount(
      static_cast<std::uint32_t>(targets.devices.size())));
  const auto render = [&](Device& device) {
    const auto index = static_cast<std::size_t>(
        std::ranges::find(targets.devices, &device) - targets.devices.begin());
    return device.Render(frame, passes, targets.films[index],
                         targets.logs[index]);
  };
  const auto start = std::chrono::steady_clock::now();
  const std::expected<void, base::core::Error> rendered =
      targets.devices.size() == 1 ? render(*targets.devices.front())
                                  : OnEachDevice(targets.devices, render);
  const auto time = std::chrono::steady_clock::now() - start;
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  return time;
}

// Returns a log for each of `devices` that keeps no record, only its counts.
std::vector<contract::pass::BatchLog> CountingLogs(std::size_t devices) {
  return std::vector<contract::pass::BatchLog>(devices);
}

// The time a configuration renders before its first timed render.
constexpr std::chrono::seconds kWarmUp{1};

// A configuration: its devices, its window, its passes and its vars. The
// devices hold one scene for the whole process.
using Configuration = std::tuple<std::vector<const Device*>, std::int64_t,
                                 std::int64_t, std::int64_t>;

// Returns the figures of the configuration `state` runs on `targets`. The
// configuration's first run measures them and warms the devices up:
//
// 1. A first render grows the films, and loads what the devices render
//    with.
// 2. A second render counts its batches and its allocations, as a timed
//    render makes them.
// 3. More renders run until all of them add up to kWarmUp.
//
// The case runs this warm-up itself, not through MinWarmUpTime. A case's
// MinWarmUpTime counts only beside a MinTime of its own, and that MinTime
// would override the suites' --benchmark_min_time. Google Benchmark's warm-up
// flag still adds its own warm-up.
std::expected<RenderFigures, base::core::Error> MeasureOnce(
    const benchmark::State& state, const RenderTargets& targets,
    const contract::product::FrameParameters& frame) {
  // Never destroyed, like the devices: the figures last the process.
  static auto* const figures = new std::map<Configuration, RenderFigures>();
  const Configuration key = {std::vector<const Device*>(targets.devices.begin(),
                                                        targets.devices.end()),
                             state.range(kWindow), state.range(kPasses),
                             state.range(kVars)};
  if (const auto found = figures->find(key); found != figures->end()) {
    return found->second;
  }
  std::chrono::steady_clock::duration rendered{};
  RenderFigures measured;
  if (auto time = TimeRender(targets, frame); time.has_value()) {
    rendered += *time;
  } else {
    return std::unexpected(time.error());
  }
  {
    std::ranges::fill(targets.logs, contract::pass::BatchLog());
    const bench::AllocationCount count;
    if (auto time = TimeRender(targets, frame); time.has_value()) {
      rendered += *time;
    } else {
      return std::unexpected(time.error());
    }
    measured.allocations = count.allocations();
  }
  for (const contract::pass::BatchLog& log : targets.logs) {
    measured.batches += log.batches().Value();
    measured.rays += log.rays();
  }
  while (rendered < kWarmUp) {
    if (auto time = TimeRender(targets, frame); time.has_value()) {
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
                   const contract::product::FrameParameters& frame,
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
  const auto rays_per_second = [](contract::pass::RayCount rays) {
    return benchmark::Counter(static_cast<double>(rays.Value()),
                              benchmark::Counter::kIsIterationInvariantRate);
  };
  state.counters["rays"] = rays_per_second(figures.rays.Total());
  state.counters["camera_rays"] = rays_per_second(figures.rays.camera);
  state.counters["bounce_rays"] = rays_per_second(figures.rays.bounce);
  state.counters["shadow_rays"] = rays_per_second(figures.rays.shadow);
}

// Reports what `tally` measured of the timed renders of `devices`: their
// occupancy and their time waiting, in seconds a render. Several devices
// also report each device's share of the passes and its time waiting.
void ReportDevices(benchmark::State& state, std::span<Device* const> devices,
                   const RenderTally& tally) {
  const double wall = Seconds(tally.time);
  const auto count = static_cast<double>(devices.size());
  double busy = 0.0;
  std::uint64_t passes = 0;
  for (std::size_t index = 0; index < devices.size(); ++index) {
    busy += Seconds(tally.busy.at(index));
    passes += tally.passes.at(index);
  }
  state.counters["occupancy"] =
      benchmark::Counter(wall > 0.0 ? busy / (count * wall) : 0.0);
  state.counters["waiting"] = benchmark::Counter(
      (count * wall - busy) / count, benchmark::Counter::kAvgIterations);
  if (devices.size() < 2) {
    return;
  }
  for (std::size_t index = 0; index < devices.size(); ++index) {
    const std::string_view name = devices[index]->name();
    state.counters[std::format("{}_share", name)] = benchmark::Counter(
        passes > 0 ? static_cast<double>(tally.passes.at(index)) /
                         static_cast<double>(passes)
                   : 0.0);
    state.counters[std::format("{}_waiting", name)] =
        benchmark::Counter(wall - Seconds(tally.busy.at(index)),
                           benchmark::Counter::kAvgIterations);
  }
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
  const std::array devices = {&device};
  RenderThroughput(state, devices);
}

void RenderThroughput(benchmark::State& state,
                      std::span<Device* const> devices) {
  const contract::product::Image image = WindowImage(state.range(kWindow));
  RenderBuffers buffers(PixelsOf(image));
  const std::array all_vars = buffers.Vars();
  const contract::product::FrameParameters frame{
      .shutter = {},
      .camera = contract::prim::CameraId{0},
      .image = image,
      .samples_per_pixel = base::quantity::SampleCount(
          static_cast<std::uint32_t>(state.range(kPasses))),
      .vars = std::span(all_vars).first(
          static_cast<std::size_t>(state.range(kVars))),
  };
  std::vector<contract::film::HostFilm> films(devices.size());
  std::vector<contract::pass::BatchLog> logs = CountingLogs(devices.size());
  const RenderTargets targets{.devices = devices, .films = films, .logs = logs};

  const std::expected<RenderFigures, base::core::Error> figures =
      MeasureOnce(state, targets, frame);
  if (!figures.has_value()) {
    state.SkipWithError(std::string(figures.error().message()));
    return;
  }
  RenderTally tally;
  for (auto _ : state) {
    std::ranges::fill(logs, contract::pass::BatchLog());
    const auto time = TimeRender(targets, frame);
    if (!time.has_value()) {
      state.SkipWithError(std::string(time.error().message()));
      return;
    }
    state.SetIterationTime(Seconds(*time));
    tally.Add(*time, logs);
  }
  ReportFigures(state, frame, *figures);
  ReportDevices(state, devices, tally);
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
