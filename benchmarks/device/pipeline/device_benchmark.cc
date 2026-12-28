// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of two things that the devices of a render share: the merge of
// their films (TakeFilms, include/umbra/contract/film/host_film.h), and the
// counter that they take their passes from (PassCounter,
// include/umbra/contract/pass/pass_counter.h).
//
// The merge. Each device averages its own samples in a film of its own. The
// merge folds the films of all the devices into one, a mean weighted by each
// film's samples. A render node runs it for every partial film that it sends
// its coordinator node (include/umbra/contract/pass/product_passes.h). Its cost
// grows with the pixels, the render vars and the devices, never with the scene.
// So on a large film, the merge is the part of a frame that more devices make
// longer.
//
// BM_TakeFilms merges K films (benchmarks/fixtures/films.h):
//
// - Each film has a window of 1080p, 4K or 8K, and holds 1 or 4 vars.
// - Each film is the mean of 16 passes, taken in 4 batches between the other
//   devices' batches. That is what a device film holds when K devices share a
//   product.
// - With ranges, the merge also gathers which passes the merged films hold, as
//   a render node does for a partial film. Without ranges, it only counts them.
//
// The timed loop reads memory that is already in use: the films are written,
// and the buffers they merge into are filled, before the loop. A take empties
// each film it merges of its passes, and leaves its means in memory. So each
// iteration first hands every film its passes back, untimed. The hand-back
// copies no byte (HostFilm::Write with nothing to write). The take then reads
// the same means again.
//
// BM_TakeFilms reports three figures:
//
// - the time per merge;
// - the bytes of films read per second;
// - that rate as a share of the roofline, the rate of a plain copy of the same
//   films into the same buffers (benchmarks/fixtures/films.h).
//
// The quick suite merges K of 1, 2 and 4 films at 1080p, without ranges. The
// full suite adds K of 1, 2, 8 and 64 at 4K and 8K, with and without ranges
// (bench::FullSuite). A case whose films and buffers do not fit in half the
// available memory is skipped with a message.
//
// The tail. The devices of a render take batches of passes from one counter
// until none is left. A faster device comes back for more, so the devices end
// close together, but not at once. The devices that find no pass left wait for
// the others' last batches. That time is the product's tail
// (include/umbra/contract/pass/batch_size.h). For example, the last batches of
// three devices, with █ on a batch and · waiting:
//
//   device 0  ██████████
//   device 1  ███████···
//   device 2  ████████··
//                    ▲ no pass is left
//
// The more devices share a product, and the fewer passes it has, the larger the
// tail's share of its time. With more devices than passes, some device finds no
// pass at all, and waits throughout. In a render, the devices that wait go on
// to the next product (include/umbra/device/pipeline/frame_render.h), which
// fills the time. A frame's last product has no next one, so its tail stays.
//
// BM_PassTail measures the tail with D simulated devices, a thread each. Their
// speeds spread evenly from 1 to 4 times the slowest's. With 4 devices, they
// are 1, 2, 3 and 4 times. The devices take batches through
// PassCounter::ForEachBatch, the loop of a real render. A device "renders" a
// batch by sleeping for the time of its passes: 1 ms or 20 ms per pass on the
// slowest device.
//
// The batches are either fixed, 4 passes each, or adaptive, sized as the
// devices of a render size theirs (include/umbra/contract/pass/batch_size.h).
// Read the two side by side, case by case, to tell what the rule costs or gains
// at the tail.
//
// The case reports the occupancy, the share of their time that the D devices
// spent on batches. The wall time runs from the first device's start to the
// last one's end:
//
//   occupancy = busy time / (D × wall time)
//
// An occupancy of 1 is a product without a tail. A slower or busier machine
// stretches both times alike, and threads that sleep do not need a core each.
// So the occupancy stays stable on a shared CI runner, where the time per
// product does not.
//
// The quick suite has 2, 4 and 16 devices, on products of 16 and 256 passes of
// 1 ms. The full suite adds 64 devices, products of 1024 passes, and passes of
// 20 ms. A batch aims to last 100 ms, so it holds only a few passes of 20 ms.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <latch>
#include <span>
#include <thread>
#include <tuple>
#include <vector>

#include "fixtures/films.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::pipeline {
namespace {

// The batches a film holds, and the passes of each batch.
constexpr std::uint32_t kBatches = 4;
constexpr std::uint32_t kBatchSize = 4;

// The passes that device `device` of `devices` took. Its batches are one in
// every `devices` that the shared counter handed out.
contract::film::PassRanges PassesOf(std::uint32_t device,
                                    std::uint32_t devices) {
  contract::film::PassRanges ranges;
  for (std::uint32_t batch = 0; batch < kBatches; ++batch) {
    const std::uint32_t first = (device + batch * devices) * kBatchSize;
    ranges.Add({.first = base::quantity::PassIndex(first),
                .end = base::quantity::PassIndex(first + kBatchSize)});
  }
  return ranges;
}

// Measures the time of a merge of films and its share of the copy rate. The
// arguments are the films, the window height, the vars, and whether the merge
// gathers the ranges (1) or not (0).
void BM_TakeFilms(benchmark::State& state) {
  const auto count = static_cast<std::uint32_t>(state.range(0));
  const contract::film::FilmLayout layout =
      fixtures::FilmLayoutOf(static_cast<std::uint32_t>(state.range(1)),
                             static_cast<std::uint32_t>(state.range(2)));
  const bool with_ranges = state.range(3) != 0;
  const base::quantity::Bytes film_bytes =
      base::quantity::BytesOf<float>(layout.floats.Value());
  if (!fixtures::Affordable((count + 1U) * film_bytes)) {
    state.SkipWithMessage("its films do not fit in half the memory available");
    return;
  }
  std::vector<contract::film::HostFilm> films(count);
  std::vector<contract::film::ZonePasses> held(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    const float value = 0.25F * static_cast<float>(index + 1);
    const contract::film::PassRanges passes = PassesOf(index, count);
    // The films' zone is of one image tile: the merge copies the films
    // whatever their zones.
    held[index] =
        contract::film::ZonePasses({.first = base::quantity::ImageTileIndex(0),
                                    .end = base::quantity::ImageTileIndex(1)},
                                   passes);
    const auto samples = static_cast<float>(passes.passes().Value());
    const std::expected<void, base::core::Error> written =
        films[index].Write(layout, held[index], [&](std::span<float> into) {
          std::ranges::fill(into.first(layout.pixels.Value()), samples);
          std::ranges::fill(into.subspan(layout.pixels.Value()), value);
          return std::expected<void, base::core::Error>();
        });
    if (!written.has_value()) {
      state.SkipWithError("a film could not be written");
      return;
    }
  }
  std::vector<float> buffers(layout.floats.Value());
  const std::vector<contract::product::FilmVar> vars =
      fixtures::FilmVarsOver(layout, buffers);
  const contract::film::FilmBuffers into{
      .counts = std::span(buffers).first(layout.pixels.Value()),
      .vars = vars,
  };

  // Hands each film its passes back, its means as they are.
  const auto unchanged = [](std::span<float>) {
    return std::expected<void, base::core::Error>();
  };
  // The time of the takes, without the hand-backs.
  std::chrono::duration<double> loop{0.0};
  for (auto _ : state) {
    state.PauseTiming();
    for (std::uint32_t index = 0; index < count; ++index) {
      benchmark::DoNotOptimize(
          films[index].Write(layout, held[index], unchanged).has_value());
    }
    state.ResumeTiming();
    const auto start = std::chrono::steady_clock::now();
    contract::film::ZonePasses ranges;
    base::quantity::ImageTilePassTotal merged = contract::film::TakeFilms(
        films, layout, into, with_ranges ? &ranges : nullptr);
    benchmark::DoNotOptimize(merged);
    benchmark::ClobberMemory();
    loop += std::chrono::steady_clock::now() - start;
  }

  // The roofline copies the same films into the same buffers. It reads a
  // film's means under the film's lock, as the merge reads them.
  std::vector<std::span<const float>> means;
  for (const contract::film::HostFilm& film : films) {
    film.Read([&](const contract::film::FilmView& view) {
      means.push_back(view.means);
    });
  }
  fixtures::ReportMergeRates(state, count * film_bytes, loop,
                             fixtures::CopyRate(means, buffers));
}

// Registers the cases of the suite that runs. Each count of films runs with
// each window height, var count and ranges setting of the suite.
void Cases(benchmark::Benchmark* benchmark) {
  benchmark->ArgNames({"films", "height", "vars", "ranges"})
      ->ArgsProduct({{1, 2, 4}, {fixtures::k1080p}, {1, 4}, {0}});
  if (bench::FullSuite()) {
    benchmark->ArgsProduct(
        {{1, 2, 8, 64}, {fixtures::k4K, fixtures::k8K}, {1, 4}, {0, 1}});
  }
  benchmark->Unit(benchmark::kMillisecond)->UseRealTime()->Apply(bench::Micro);
}

BENCHMARK(BM_TakeFilms)->Apply(Cases);

// The passes of each of BM_PassTail's fixed batches.
constexpr std::uint32_t kTailBatchSize = 4;
// How many times faster than the slowest the fastest device renders.
constexpr double kFastestSpeed = 4.0;

// The time a pass takes on simulated device `device` of `devices`. The
// devices' speeds spread evenly from 1 to kFastestSpeed. The slowest device
// takes `slowest` a pass.
std::chrono::nanoseconds PassTimeOf(std::uint32_t device, std::uint32_t devices,
                                    std::chrono::milliseconds slowest) {
  const double spread =
      devices > 1 ? static_cast<double>(device) / (devices - 1) : 0.0;
  const double speed = 1.0 + ((kFastestSpeed - 1.0) * spread);
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::nano>(slowest) / speed);
}

// What one simulated device did with a product: when it started, when it
// ended, and the batches it rendered.
struct SimulatedRun {
  // The time before the device takes its first batch, and the time after it
  // finds no pass left.
  std::chrono::steady_clock::time_point start;
  std::chrono::steady_clock::time_point end;
  // The device's batches, each timed from its taking to its end.
  contract::pass::BatchLog log;
};

// Measures the occupancy of devices that share a product's passes. The
// arguments are the devices, the product's passes, the milliseconds of a pass
// on the slowest device, and whether the batches are adaptive (1) or fixed
// (0).
void BM_PassTail(benchmark::State& state) {
  const auto devices = static_cast<std::uint32_t>(state.range(0));
  const auto passes = static_cast<std::uint32_t>(state.range(1));
  const std::chrono::milliseconds slowest(state.range(2));
  const contract::pass::BatchSize size =
      state.range(3) != 0 ? contract::pass::BatchSize()
                          : contract::pass::BatchSize::Fixed(
                                base::quantity::PassCount(kTailBatchSize));
  // Each device keeps its size from one product to the next, as a device
  // keeps it for the whole run.
  std::vector<contract::pass::BatchSize> sizes(devices, size);
  double occupancy = 0.0;
  for (auto _ : state) {
    contract::pass::PassCounter counter{base::quantity::SampleCount(passes)};
    counter.ExpectDevices(base::quantity::DeviceCount(devices));
    std::vector<SimulatedRun> runs(devices);
    // Every device starts once all are made, as a render starts them
    // together. The threads join as the block ends.
    std::latch ready(devices);
    {
      std::vector<std::jthread> threads;
      threads.reserve(devices);
      for (std::uint32_t device = 0; device < devices; ++device) {
        threads.emplace_back([&, device] {
          const std::chrono::nanoseconds pass =
              PassTimeOf(device, devices, slowest);
          SimulatedRun& run = runs[device];
          ready.arrive_and_wait();
          run.start = std::chrono::steady_clock::now();
          // A sleep never fails.
          std::ignore = counter.ForEachBatch(
              sizes[device], run.log, [&](contract::film::PassBatch batch) {
                std::this_thread::sleep_for(pass * batch.size().Value());
                return std::expected<void, base::core::Error>();
              });
          run.end = std::chrono::steady_clock::now();
        });
      }
    }

    auto first = runs.front().start;
    auto last = runs.front().end;
    std::chrono::duration<double> busy{0};
    for (const SimulatedRun& run : runs) {
      first = std::min(first, run.start);
      last = std::max(last, run.end);
      busy += run.log.time();
    }
    const std::chrono::duration<double> wall = last - first;
    state.SetIterationTime(wall.count());
    occupancy += busy / (wall * devices);
  }
  state.counters["occupancy"] =
      occupancy / static_cast<double>(state.iterations());
}

// Registers the cases of the suite that runs. Each count of devices runs
// with each count of passes of the suite, with fixed and adaptive batches.
void PassTailCases(benchmark::Benchmark* benchmark) {
  benchmark->ArgNames({"devices", "passes", "pass_ms", "adaptive"})
      ->ArgsProduct({{2, 4, 16}, {16, 256}, {1}, {0, 1}});
  if (bench::FullSuite()) {
    benchmark->ArgsProduct({{2, 4, 16, 64}, {1024}, {1}, {0, 1}})
        ->ArgsProduct({{64}, {16, 256}, {1}, {0, 1}})
        ->ArgsProduct({{2, 4, 16, 64}, {16, 256}, {20}, {0, 1}});
  }
  benchmark->Unit(benchmark::kMillisecond)
      ->UseManualTime()
      ->Apply(bench::Micro);
}

BENCHMARK(BM_PassTail)->Apply(PassTailCases);

}  // namespace
}  // namespace umbra::device::pipeline
