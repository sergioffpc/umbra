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

#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::bench {

// The interquartile range of `values`, in their unit; 0 for fewer than two.
// Each quartile interpolates linearly between the two order statistics
// around it.
[[nodiscard]] double Iqr(const std::vector<double>& values);

// Applies the micro defaults to a case: the "iqr" aggregate, beside Google
// Benchmark's own.
void Micro(benchmark::Benchmark* benchmark);

}  // namespace umbra::bench

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_BENCHMARKS_MICRO_H_
