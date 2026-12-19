# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The CPU device's benchmarks. The cases of a commit and of a render are
# shared with the GPU device's (../pipeline/).

umbra_add_benchmark(
  umbra_device_cpu_benchmarks
  SOURCES
  cpu_device_benchmark.cc
  ../pipeline/commit_cases.cc
  ../pipeline/render_throughput.cc
  DEPENDS
  base::bridge::embree
  base::core
  base::identity
  base::math
  base::quantity
  contract::metric
  contract::prim
  contract::product
  device::cpu
  device::pipeline)
