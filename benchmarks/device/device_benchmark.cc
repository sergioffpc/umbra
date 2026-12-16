// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of two things every device of a render shares: the merge of
// their films (TakeFilms, include/umbra/device/host_film.h), and the
// counter they take their passes from (PassCounter,
// include/umbra/device/pass_counter.h).
//
// The merge: at the end of every product the render pass folds the film of each
// device that rendered it into the render buffers, a running mean weighted by
// the passes of each film; with a display it does the same for every update it
// shows. The merge stands between the last batch and the image written, and its
// cost grows with the window, the vars and the devices, never with the scene:
// on a large film it is the part of a frame that more devices make longer.
//
// BM_TakeFilms merges K films of a window of 1080p, 4K or 8K holding 1 or 4
// vars (benchmarks/fixtures/films.h), each film the mean of 16 passes taken in
// 4 batches between the other devices' batches, as a device's film of a product
// shared by K devices holds. With ranges it also gathers the passes the merged
// films hold, as the render pass does for a checkpoint; without, as it does for
// a display. The films are written and the render buffers allocated and touched
// before the timed loop, so a merge reads memory that is already mapped. A take
// empties each film it merges of its passes, leaving its means, so each
// iteration first hands every film its passes back, untimed, which copies no
// byte of it (HostFilm::Write with nothing to write), and the take then reads
// the same means again. It reports the time per merge, the bytes of films read
// per second, and that rate's share of a memcpy over the same films into the
// same buffers: the roofline.
//
// The quick suite merges K of 1, 2 and 4 films at 1080p without ranges,
// the merges of an everyday render; the full suite adds K of 1, 2, 8 and
// 64 at 4K and 8K, with and without ranges (bench::FullSuite). A case
// whose films do not fit in half the available memory is skipped with a
// message.
//
// The tail of a product
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md): the
// devices of a render take batches of passes from one counter until none
// is left, a faster device coming back for more, so they end close
// together, but not at once. Once the counter is exhausted, the devices
// that hold the last batches still render them, and every other one
// waits: the product's tail. The more devices share a product and the
// fewer passes it has, the larger the share of its time the tail takes; a
// device that finds no pass at all, as in a cluster of more devices than
// the product has passes, waits throughout. Moving on to the next product
// on the devices that wait (src/delegate/frame_render.h) is what fills that
// time, but for a frame's last product.
//
// BM_PassTail has D simulated devices, a thread each, of speeds spread
// evenly from 1 to 4 times the slowest's, take batches through
// PassCounter::ForEachBatch, each batch "rendered" by sleeping for its passes'
// time, 1 ms or 20 ms a pass on the slowest device. The batches are either
// fixed, 4 passes each, or adaptive, sized as a render's devices size theirs
// (include/umbra/device/batch_size.h): the two are read side by side, case by
// case, to tell what the rule costs or gains at the tail. Each device records
// its batches in a BatchLog, as a render does, and the case reports the
// occupancy: the time the devices spent on batches over the time they could
// have, D times the product's wall time, from the first device's start to the
// last one's end; 1 is a product without a tail. A ratio of times that a slower
// or busier machine stretches alike, with threads that sleep rather than need a
// core each, it stays stable on a CI runner, where the time per product does
// not. The quick suite has 2, 4 and 16 devices on products of 16 and 256 passes
// of 1 ms; the full suite adds 64 devices, products of 1024 passes, and passes
// of 20 ms, of which a batch of the target's 100 ms holds only a few.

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
#include "umbra/core/error.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/device.h"
#include "umbra/device/film_layout.h"

namespace umbra::device {
namespace {

// The batches a film holds, and the passes of each.
constexpr std::uint32_t kBatches = 4;
constexpr std::uint32_t kBatchSize = 4;

// The passes device `device` of `devices` took: its batches, one in every
// `devices` the shared counter handed out.
PassRanges PassesOf(std::uint32_t device, std::uint32_t devices) {
  PassRanges ranges;
  for (std::uint32_t batch = 0; batch < kBatches; ++batch) {
    const std::uint32_t first = (device + batch * devices) * kBatchSize;
    ranges.Add({.first = first, .end = first + kBatchSize});
  }
  return ranges;
}

// Arguments: films, window height, vars, and whether the ranges are
// gathered (1) or not (0).
void BM_TakeFilms(benchmark::State& state) {
  const auto count = static_cast<std::uint32_t>(state.range(0));
  const FilmLayout layout =
      fixtures::FilmLayoutOf(static_cast<std::uint32_t>(state.range(1)),
                             static_cast<std::uint32_t>(state.range(2)));
  const bool with_ranges = state.range(3) != 0;
  const std::uint64_t film_bytes = layout.floats * sizeof(float);
  if (!fixtures::Affordable((count + 1) * film_bytes)) {
    state.SkipWithMessage("its films do not fit in half the memory available");
    return;
  }
  std::vector<HostFilm> films(count);
  std::vector<PassRanges> held(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    const float value = 0.25F * static_cast<float>(index + 1);
    const PassRanges passes = PassesOf(index, count);
    held[index] = passes;
    const auto samples = static_cast<float>(passes.passes());
    const std::expected<void, core::Error> written =
        films[index].Write(layout, passes, [&](std::span<float> into) {
          std::ranges::fill(into.first(layout.pixels), samples);
          std::ranges::fill(into.subspan(layout.pixels), value);
          return std::expected<void, core::Error>();
        });
    if (!written.has_value()) {
      state.SkipWithError("a film could not be written");
      return;
    }
  }
  std::vector<float> buffers(layout.floats);
  const std::vector<FilmVar> vars = fixtures::FilmVarsOver(layout, buffers);
  const FilmBuffers into{
      .counts = std::span(buffers).first(layout.pixels),
      .vars = vars,
  };

  // Hands each film its passes back, its means as they are.
  const auto unchanged = [](std::span<float>) {
    return std::expected<void, core::Error>();
  };
  // The time the takes took, without the hand-backs.
  std::chrono::duration<double> loop{0.0};
  for (auto _ : state) {
    state.PauseTiming();
    for (std::uint32_t index = 0; index < count; ++index) {
      benchmark::DoNotOptimize(
          films[index].Write(layout, held[index], unchanged).has_value());
    }
    state.ResumeTiming();
    const auto start = std::chrono::steady_clock::now();
    PassRanges ranges;
    std::uint32_t merged =
        TakeFilms(films, layout, into, with_ranges ? &ranges : nullptr);
    benchmark::DoNotOptimize(merged);
    benchmark::ClobberMemory();
    loop += std::chrono::steady_clock::now() - start;
  }

  // The roofline: the same films copied into the same buffers. A film's
  // means are read under its lock, as the merge reads them.
  std::vector<std::span<const float>> means;
  for (const HostFilm& film : films) {
    film.Read([&](const FilmView& view) { means.push_back(view.means); });
  }
  fixtures::ReportMergeRates(state, count * film_bytes, loop,
                             fixtures::CopyRate(means, buffers));
}

// The cases of the suite run: every count of films with every window
// height, var count and ranges setting of the suite.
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

// The time a pass takes on simulated device `device` of `devices`, whose
// speeds are spread evenly from 1 to kFastestSpeed, the slowest taking
// `slowest` a pass.
std::chrono::nanoseconds PassTimeOf(std::uint32_t device, std::uint32_t devices,
                                    std::chrono::milliseconds slowest) {
  const double spread =
      devices > 1 ? static_cast<double>(device) / (devices - 1) : 0.0;
  const double speed = 1.0 + ((kFastestSpeed - 1.0) * spread);
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::nano>(slowest) / speed);
}

// What one simulated device did with a product: when it started and
// ended, and the batches it rendered.
struct SimulatedRun {
  // Before its first batch taken, and after it found no pass left.
  std::chrono::steady_clock::time_point start;
  std::chrono::steady_clock::time_point end;
  // The time of its batches, each from taking it to its end, summed.
  BatchLog log;
};

// Arguments: devices, the product's passes, the milliseconds of a pass on
// the slowest device, and whether the batches are adaptive (1) or fixed (0).
void BM_PassTail(benchmark::State& state) {
  const auto devices = static_cast<std::uint32_t>(state.range(0));
  const auto passes = static_cast<std::uint32_t>(state.range(1));
  const std::chrono::milliseconds slowest(state.range(2));
  const BatchSize size =
      state.range(3) != 0 ? BatchSize() : BatchSize::Fixed(kTailBatchSize);
  double occupancy = 0.0;
  for (auto _ : state) {
    PassCounter counter(passes);
    std::vector<SimulatedRun> runs(devices);
    // Every device starts once all of them are made, as a render starts
    // them together; the threads join as the block ends.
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
          std::ignore =
              counter.ForEachBatch(size, run.log, [&](PassBatch batch) {
                std::this_thread::sleep_for(pass * batch.size());
                return std::expected<void, core::Error>();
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

// The cases of the suite run: every count of devices with every count of
// passes of the suite, with fixed batches and adaptive ones.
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
}  // namespace umbra::device
