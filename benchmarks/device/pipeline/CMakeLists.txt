# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The films' merge and the pass counter. commit_cases.cc and
# render_throughput.cc hold the cases of a commit and of a render on any
# device: the benchmarks of the CPU and GPU devices compile them.

umbra_add_benchmark(
  umbra_device_pipeline_benchmarks
  SOURCES
  device_benchmark.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  contract::film
  contract::pass
  contract::product
  device::pipeline)
