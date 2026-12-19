// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The statistics that every micro benchmark reports. Google Benchmark
// computes the mean, the median, the standard deviation and the coefficient
// of variation over a case's repetitions. This file adds the interquartile
// range. A case opts in with `BENCHMARK(BM_Case)->Apply(bench::Micro);`.
// The warm-up, the repetitions and their random interleaving are flags.
// benchmarks/main.cc gives them defaults, and `forge bench` sets them per
// suite.
//
// `forge bench` runs one of three suites. It names the suite in the
// environment variable UMBRA_BENCH_SUITE:
// - "quick": the sizes that a run on a laptop or in CI finishes in minutes;
// - "full": the quick sizes and the sizes of a production scene;
// - "smoke": every quick case, once.
//
// A case adds its larger sizes only when FullSuite() holds. The executable
// run by hand, with no suite, thus runs the quick sizes.
//
// Timings of the same code are not normally distributed. Most repetitions
// cluster near the true cost. A few run long: the scheduler moves the
// thread, an interrupt lands, or another process takes the cache. The mean
// and the standard deviation follow those few. The median and the
// interquartile range do not.
//
// The interquartile range is the width of the middle half of the
// repetitions. The quartile Q₁ is the value that a quarter of them lie
// below. The quartile Q₃ is the value that three quarters lie below.
//
//   IQR = Q₃ − Q₁
//
// The run cannot tell apart two medians whose IQR bands overlap.

#pragma once

#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::bench {

// The quantile `p` of `values`, in their unit, with `p` in [0, 1]. It is 0
// when `values` is empty. Iqr takes its quartiles the same way. A case that
// times each iteration itself reads its median (p = 0.5) and its tail
// (p = 0.99) with Quantile.
[[nodiscard]] double Quantile(std::vector<double> values, double p);

// The interquartile range of `values`, in their unit. It is 0 for fewer
// than two values. Each quartile interpolates linearly between the two
// order statistics around it.
[[nodiscard]] double Iqr(const std::vector<double>& values);

// Whether the run is of the full suite, that is, UMBRA_BENCH_SUITE is
// "full". The cases read it while they register, before any thread starts.
[[nodiscard]] bool FullSuite();

// Applies the micro defaults to a case: the "iqr" aggregate, beside Google
// Benchmark's own.
void Micro(benchmark::Benchmark* benchmark);

// Counts the allocations of every thread while the object lives. It counts
// one piece of a case's work. Google Benchmark's "allocs_per_iter" counts
// the whole loop instead.
//
// AllocationCount reads the allocator that benchmarks/main.cc defines. That
// allocator counts only while a count runs. AllocationCount starts a count
// when none runs, and stops that count as it ends. Inside Google
// Benchmark's counting run, it reads on top of that run's count. Only one
// AllocationCount lives at a time.
class AllocationCount {
 public:
  AllocationCount();
  AllocationCount(const AllocationCount&) = delete;
  AllocationCount& operator=(const AllocationCount&) = delete;
  AllocationCount(AllocationCount&&) = delete;
  AllocationCount& operator=(AllocationCount&&) = delete;
  ~AllocationCount();

  // The blocks allocated since the object was made. A realloc that moves or
  // grows a block counts as one.
  [[nodiscard]] std::int64_t allocations() const;

 private:
  // The allocator's count of blocks when the object was made.
  std::int64_t start_ = 0;
  // Whether this object started the count, and so stops it.
  bool started_ = false;
};

}  // namespace umbra::bench

UMBRA_ASSUME_NONNULL_END
