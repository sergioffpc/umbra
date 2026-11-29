// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Entry point of every benchmark executable (see umbra_add_benchmark): runs
// the Google Benchmark cases linked into it, on a main thread whose
// floating-point state is the one umbra renders with, so that a benchmark
// times the arithmetic a render does. Subnormal flushing: see
// include/umbra/core/floating_point.h.

#include <benchmark/benchmark.h>

#include "umbra/core/floating_point.h"

int main(int argc, char** argv) {
  // Before any case runs: with subnormals not flushed, a case would time
  // microcode assists a render never pays.
  umbra::core::ConfigureThreadFloatingPoint();
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}
