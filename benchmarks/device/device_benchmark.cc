// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of the merge of the devices' films (MergeFilms, see
// include/umbra/device/device.h). At the end of every product the render
// pass folds the film of each device that rendered it into the render
// buffers, a running mean weighted by the passes of each film; with a
// display it does the same for every update it shows. The merge stands
// between the last batch and the image written, and its cost grows with
// the window, the vars and the devices, never with the scene: on a large
// film it is the part of a frame that more devices make longer.
//
// BM_MergeFilms merges K films of a window of 1080p, 4K or 8K holding 1 or
// 4 vars (benchmarks/fixtures/films.h), each film the mean of 16 passes
// taken in 4 batches between the other devices' batches, as a device's
// film of a product shared by K devices holds. With ranges it also
// gathers the passes the merged films hold, as the render pass does for a
// checkpoint; without, as it does for a display. The films are written and
// the render buffers allocated and touched before the timed loop, so a
// merge reads memory that is already mapped. It reports the time per
// merge, the bytes of films read per second, and that rate's share of a
// memcpy over the same films into the same buffers: the roofline.
//
// The quick suite merges K of 1, 2 and 4 films at 1080p without ranges,
// the merges of an everyday render; the full suite adds K of 1, 2, 8 and
// 64 at 4K and 8K, with and without ranges (bench::FullSuite). A case
// whose films do not fit in half the available memory is skipped with a
// message.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "fixtures/films.h"
#include "micro.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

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
void BM_MergeFilms(benchmark::State& state) {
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
  for (std::uint32_t index = 0; index < count; ++index) {
    const float value = 0.25F * static_cast<float>(index + 1);
    const std::expected<void, core::Error> written = films[index].Write(
        layout.floats, PassesOf(index, count), [&](std::span<float> into) {
          std::ranges::fill(into, value);
          return std::expected<void, core::Error>();
        });
    if (!written.has_value()) {
      state.SkipWithError("a film could not be written");
      return;
    }
  }
  std::vector<float> buffers(layout.floats);
  const std::vector<FilmVar> vars = fixtures::FilmVarsOver(layout, buffers);

  const auto start = std::chrono::steady_clock::now();
  for (auto _ : state) {
    PassRanges ranges;
    std::uint64_t merged =
        MergeFilms(films, layout, vars, with_ranges ? &ranges : nullptr);
    benchmark::DoNotOptimize(merged);
    benchmark::ClobberMemory();
  }
  const std::chrono::duration<double> loop =
      std::chrono::steady_clock::now() - start;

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

BENCHMARK(BM_MergeFilms)->Apply(Cases);

}  // namespace
}  // namespace umbra::device
