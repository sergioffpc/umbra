// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The numbers that a micro benchmark reports, and how to read them. This file
// owns the median and the spread of a set of timings, and the noise band: the
// range within which two timings do not differ for certain.
//
// A micro benchmark times one piece of umbra, such as the merge of the devices'
// films, and not a whole render. Google Benchmark, the library that runs the
// benchmarks, calls each such piece a case. A case does its piece of work in a
// loop:
//
// - An iteration is one turn of the loop.
// - A repetition is one timing. It runs many iterations, or as few as one when
//   the work is long, and gives the mean time per iteration.
// - A case has several repetitions, 5 by default (benchmarks/main.cc).
//
// The problem. The same code does not take the same time twice. Most
// repetitions lie close together, near what the code costs. A few take longer:
// the system moves the thread to another core, the hardware interrupts it, or
// another process takes the cache. Such events add time, and none takes time
// away. So they do not cancel out in a mean. For example, five repetitions may
// take
//
//   10.0   10.1   10.2   10.3   14.0  ms
//
// Their mean is 10.92 ms, more than four of the five took. One slow repetition
// moved it that far.
//
// The median and the spread. Put the repetitions in order. The median is the
// one in the middle, here 10.2 ms. Had the slow repetition taken 140 ms, the
// median would be the same.
//
// The spread says how far apart the repetitions lie. It is the width of their
// middle half. The quartile Q₁ is the value that a quarter of the repetitions
// lie below, and the quartile Q₃ the value that three quarters lie below. The
// distance between them is the interquartile range, or IQR:
//
//   10.0   10.1   10.2   10.3   14.0  ms
//           Q₁   median   Q₃
//            ├─────────────┤
//              IQR = 0.2 ms
//
// The slow repetition is outside the middle half, so it does not count. The
// standard deviation, which measures the spread around the mean, is 1.7 ms
// here, all but a little of it from that one repetition. The formula:
//
//   IQR = Q₃ − Q₁
//
// A quartile may fall between two repetitions. benchmarks/micro.cc says how it
// is computed then.
//
// The noise band. Someone changes the code and times it again, and the median
// moves. The code may have changed speed, or it may be chance. The band from Q₁
// to Q₃ shows where the timings of a run usually lie. While the bands of two
// runs overlap, the runs do not tell their medians apart:
//
//   ms          10.0 10.1 10.2 10.3 10.4 10.5 10.6 10.7
//   before            ├────●────┤
//   change A               ├─────────●────┤             overlaps: noise
//   change B                              ├────●────┤   apart: slower
//
// `forge bench --compare` reads two runs this way. It also takes a change of
// less than 2% as noise, whatever the bands (forge/bench_compare.py).
//
// What this file adds. Google Benchmark computes the mean, the median, the
// standard deviation and the coefficient of variation, which is the standard
// deviation over the mean. This file adds the IQR. A case asks for it with
// `BENCHMARK(BM_Case)->Apply(bench::Micro);`. The warm-up, the count of
// repetitions and their order are flags of the command line. benchmarks/main.cc
// gives them defaults, and `forge bench` sets them for each suite.
//
// The suites. A suite is a choice of how much to run. `forge bench` runs one of
// three, and names it in the environment variable UMBRA_BENCH_SUITE:
//
// - "quick": the sizes that a run on a laptop or in CI finishes in minutes;
// - "full": the quick sizes, and the sizes of a production scene;
// - "smoke": every quick case, once, to find a case that crashes.
//
// A case adds its larger sizes only when FullSuite() holds. So an executable
// run by hand, with no suite, runs the quick sizes.

#pragma once

#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::bench {

// The quantile `p` of `values`, in their unit: the value that a share `p` of
// them lie below, with `p` in [0, 1]. The median is the quantile 0.5. The
// result is 0 when `values` is empty. A case that times each iteration itself
// reads its median with `p` = 0.5, and its slowest iterations with `p` = 0.99:
// only one in a hundred takes longer.
[[nodiscard]] double Quantile(std::vector<double> values, double p);

// The interquartile range of `values`, in their unit (see the top of this
// file). It is 0 for fewer than two values. Its quartiles are the quantiles
// 0.25 and 0.75, computed as Quantile does.
[[nodiscard]] double Iqr(const std::vector<double>& values);

// Whether the run is of the full suite, that is, UMBRA_BENCH_SUITE is "full".
// The cases read it while they register, before any thread starts.
[[nodiscard]] bool FullSuite();

// Applies the micro defaults to a case: the "iqr" aggregate, beside Google
// Benchmark's own.
void Micro(benchmark::Benchmark* benchmark);

// Counts the memory allocations of every thread while the object lives. A case
// uses it to count those of one piece of its work. Google Benchmark's
// "allocs_per_iter" counts the whole loop instead.
//
// AllocationCount reads the counts of the allocator that benchmarks/main.cc
// defines. That allocator counts only while a count runs. When none runs,
// AllocationCount starts one, and stops it as the object ends. Google Benchmark
// may already be counting. Then AllocationCount reads the difference from where
// that count stood. Only one AllocationCount lives at a time.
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
