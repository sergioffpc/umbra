// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of the merge of the films of the devices of a render (TakeFilms,
// include/umbra/contract/film/host_film.h).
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

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "fixtures/films.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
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

}  // namespace
}  // namespace umbra::device::pipeline
