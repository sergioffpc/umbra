// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the quantiles and the IQR of benchmarks/micro.h are computed.
//
// 1. Quantile and Iqr sort a copy of the n values, from x₍₀₎, the least, to
//    x₍ₙ₋₁₎, the greatest.
// 2. The quantile p lies a share p of the way from the first position to the
//    last. That is the position h = (n − 1)·p, counted from 0.
// 3. When h falls between two positions, the quantile lies between their two
//    values, as far along as h does.
// 4. The IQR is the quantile 3/4 minus the quantile 1/4.
//
// For example, take the values 10, 12, 16 and 20, at the positions 0 to 3. The
// quantile 1/4 is at h = 3 · 1/4 = 0.75, three quarters of the way from 10 to
// 12. So it is 11.5. The quantile 3/4 is at h = 2.25, a quarter of the way from
// 16 to 20. So it is 17, and the IQR is 5.5.
//
// There are other ways to place a quantile between two values. This one is
// definition 7 of Hyndman and Fan, and the default of R, of NumPy and of
// spreadsheets. forge uses it too. So a quartile that forge or a reader
// computes from the same repetitions agrees with this file's. With ⌊h⌋ the
// whole part of h, the quantile is
//
//   Q(p) = x₍⌊h⌋₎ + (h − ⌊h⌋)·(x₍⌊h⌋+1₎ − x₍⌊h⌋₎)
//
// Sources:
// - Rob J. Hyndman and Yanan Fan, "Sample Quantiles in Statistical Packages",
//   The American Statistician 50(4), 1996, pp. 361–365,
//   doi:10.1080/00031305.1996.10473566; definition 7, section 2.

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
