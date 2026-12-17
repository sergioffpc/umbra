// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The micro defaults of benchmarks/micro.h.
//
// 1. Quantile and Iqr sort a copy of the values, x₍₀₎ ≤ … ≤ x₍ₙ₋₁₎.
// 2. The quantile p lies at the fractional position h = (n − 1)·p, counted
//    from 0. The quantile interpolates linearly between the two values
//    around h. This is definition 7 of Hyndman and Fan, the default of R,
//    NumPy and spreadsheets. A value that forge or a reader computes from
//    the same repetitions thus agrees.
// 3. The IQR is the quantile at 3/4 minus the quantile at 1/4.
//
// The quantile of step 2:
//
//   Q(p) = x₍⌊h⌋₎ + (h − ⌊h⌋)·(x₍⌊h⌋+1₎ − x₍⌊h⌋₎)
//
// Hyndman, R. J. and Fan, Y. "Sample Quantiles in Statistical Packages".
// The American Statistician 50(4), 1996, pp. 361–365.
// https://doi.org/10.1080/00031305.1996.10473566 (definition 7, section 2).

#include "micro.h"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace umbra::bench {
namespace {

// The quantile `p` of `sorted`, with `p` in [0, 1]. `sorted` is ascending
// and not empty.
double SortedQuantile(const std::vector<double>& sorted, double p) {
  const double position = static_cast<double>(sorted.size() - 1) * p;
  const double below = std::floor(position);
  const auto index = static_cast<std::size_t>(below);
  if (index + 1 >= sorted.size()) {
    return sorted.back();
  }
  return sorted.at(index) +
         ((position - below) * (sorted.at(index + 1) - sorted.at(index)));
}

}  // namespace

double Quantile(std::vector<double> values, double p) {
  if (values.empty()) {
    return 0.0;
  }
  std::ranges::sort(values);
  return SortedQuantile(values, p);
}

double Iqr(const std::vector<double>& values) {
  if (values.size() < 2) {
    return 0.0;
  }
  std::vector<double> sorted = values;
  std::ranges::sort(sorted);
  return SortedQuantile(sorted, 0.75) - SortedQuantile(sorted, 0.25);
}

bool FullSuite() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts.
  const char* suite = std::getenv("UMBRA_BENCH_SUITE");
  return suite != nullptr && std::string_view(suite) == "full";
}

void Micro(benchmark::Benchmark* benchmark) {
  benchmark->ComputeStatistics("iqr", Iqr);
}

}  // namespace umbra::bench
