// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The statistics every micro benchmark reports, beyond the ones Google
// Benchmark computes over the repetitions of a case (mean, median, standard
// deviation and coefficient of variation). A case opts in with
// `BENCHMARK(BM_Case)->Apply(bench::Micro);`. The warm-up, the repetitions
// and their random interleaving are flags, which benchmarks/main.cc
// defaults, so that `forge bench` can set them per suite.
//
// `forge bench` runs one of three suites, which it also names in the
// environment variable UMBRA_BENCH_SUITE: "quick", the sizes a run on a
// laptop or CI finishes in minutes; "full", which adds the sizes of a
// production scene; and "smoke", every quick case once. A case adds its
// larger sizes only when FullSuite() holds, so that the executable run by
// hand, with no suite, runs the quick sizes.
//
// Timings of the same code are not normally distributed: most repetitions
// cluster near the true cost, and a few run long when the scheduler moves
// the thread, an interrupt lands or another process takes the cache. The
// mean and the standard deviation follow those few; the median and the
// interquartile range do not. The interquartile range, IQR = Q₃ − Q₁, is
// the width of the middle half of the repetitions: Q₁ is the value a
// quarter of them lie below, Q₃ the value three quarters lie below. Two
// medians whose IQR bands overlap are not told apart by the run.

#ifndef UMBRA_BENCHMARKS_MICRO_H_
#define UMBRA_BENCHMARKS_MICRO_H_

#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::bench {

// The quantile `p`, within 0 and 1, of `values`, in their unit, as Iqr
// takes its quartiles; 0 for no value. A case that times each iteration
// itself reads its median (p = 0.5) and its tail (p = 0.99) with it.
[[nodiscard]] double Quantile(std::vector<double> values, double p);

// The interquartile range of `values`, in their unit; 0 for fewer than two.
// Each quartile interpolates linearly between the two order statistics
// around it.
[[nodiscard]] double Iqr(const std::vector<double>& values);

// Whether the run is of the full suite: UMBRA_BENCH_SUITE is "full". Read
// while the cases register, before any thread starts.
[[nodiscard]] bool FullSuite();

// Applies the micro defaults to a case: the "iqr" aggregate, beside Google
// Benchmark's own.
void Micro(benchmark::Benchmark* benchmark);

// Counts the allocations of every thread while it lives: those of one
// piece of a case's work, where Google Benchmark's "allocs_per_iter"
// counts its whole loop. It reads the allocator benchmarks/main.cc
// defines, which counts while a count runs: it starts a count when none
// runs, and stops it as it ends; inside the run Google Benchmark counts, it
// counts on top of that run's count. One at a time.
class AllocationCount {
 public:
  AllocationCount();
  AllocationCount(const AllocationCount&) = delete;
  AllocationCount& operator=(const AllocationCount&) = delete;
  AllocationCount(AllocationCount&&) = delete;
  AllocationCount& operator=(AllocationCount&&) = delete;
  ~AllocationCount();

  // The blocks allocated since it was made, a realloc that moves or grows
  // one included.
  [[nodiscard]] std::int64_t allocations() const;

 private:
  // The allocator's count of blocks when it was made.
  std::int64_t start_ = 0;
  // Whether it started the count, and so stops it.
  bool started_ = false;
};

}  // namespace umbra::bench

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_BENCHMARKS_MICRO_H_
