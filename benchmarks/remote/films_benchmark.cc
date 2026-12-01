// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of the coordinator's merge of a distributed render's films
// (MergeInSessionOrder, see include/umbra/remote/films.h). At the end of
// every product the coordinator holds one film per worker, each the merge
// of that worker's devices, and folds them into the product's film in the
// order of their session ids, whatever order they arrived in. It runs once
// the last film has come, so the whole render waits on it, and it is the
// one merge whose count of films grows with the cluster: 64 workers merge
// 64 films on one machine.
//
// BM_MergeInSessionOrder merges K films of a window of 1080p, 4K or 8K
// holding 1 or 4 vars (benchmarks/fixtures/films.h), each the mean of 16
// passes, held in the reverse order of their sessions, as films that
// arrived last to first, so that the merge sorts them. The films are
// written and the product's film allocated and touched before the timed
// loop. It reports the time per merge, the bytes of films read per second,
// and that rate's share of a memcpy over the same films into the same
// buffer: the roofline.
//
// The quick suite merges K of 1, 2 and 4 films at 1080p; the full suite
// adds K of 1, 2, 8 and 64 at 4K and 8K (bench::FullSuite). A case whose
// films do not fit in half the available memory is skipped with a
// message.

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

#include "fixtures/films.h"
#include "micro.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/remote/films.h"

namespace umbra::remote {
namespace {

// The passes each worker's film averages.
constexpr std::uint64_t kPasses = 16;

// Arguments: films, window height and vars.
void BM_MergeInSessionOrder(benchmark::State& state) {
  const auto count = static_cast<std::uint32_t>(state.range(0));
  const device::FilmLayout layout =
      fixtures::FilmLayoutOf(static_cast<std::uint32_t>(state.range(1)),
                             static_cast<std::uint32_t>(state.range(2)));
  const std::uint64_t film_bytes = layout.floats * sizeof(float);
  if (!fixtures::Affordable((count + 1) * film_bytes)) {
    state.SkipWithMessage("its films do not fit in half the memory available");
    return;
  }
  std::vector<std::vector<float>> means(count);
  std::vector<SessionFilm> films;
  std::vector<std::span<const float>> spans;
  for (std::uint32_t index = 0; index < count; ++index) {
    means[index].assign(layout.floats, 0.25F * static_cast<float>(index + 1));
    films.push_back({
        .session = count - index,
        .film = {.means = means[index], .passes = kPasses},
    });
    spans.emplace_back(means[index]);
  }
  std::vector<float> into(layout.floats);

  const auto start = std::chrono::steady_clock::now();
  for (auto _ : state) {
    std::uint64_t merged = MergeInSessionOrder(films, layout, into);
    benchmark::DoNotOptimize(merged);
    benchmark::ClobberMemory();
  }
  const std::chrono::duration<double> loop =
      std::chrono::steady_clock::now() - start;

  fixtures::ReportMergeRates(state, count * film_bytes, loop,
                             fixtures::CopyRate(spans, into));
}

// The cases of the suite run: every count of films with every window
// height and var count of the suite.
void Cases(benchmark::Benchmark* benchmark) {
  benchmark->ArgNames({"films", "height", "vars"})
      ->ArgsProduct({{1, 2, 4}, {fixtures::k1080p}, {1, 4}});
  if (bench::FullSuite()) {
    benchmark->ArgsProduct(
        {{1, 2, 8, 64}, {fixtures::k4K, fixtures::k8K}, {1, 4}});
  }
  benchmark->Unit(benchmark::kMillisecond)->UseRealTime()->Apply(bench::Micro);
}

BENCHMARK(BM_MergeInSessionOrder)->Apply(Cases);

}  // namespace
}  // namespace umbra::remote
