# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The GPU device's benchmarks, which load the GPU module as umbra does:
# building them builds it. The cases of a commit and of a render are shared
# with the CPU device's (../pipeline/). The combined cases render on the GPU
# and a CPU device at once.

umbra_add_benchmark(
  umbra_device_gpu_benchmarks
  SOURCES
  module_benchmark.cc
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
  device::gpu
  device::pipeline)
add_dependencies(umbra_device_gpu_benchmarks umbra_device_gpu_backend)
