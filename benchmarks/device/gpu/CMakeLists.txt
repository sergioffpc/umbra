# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The GPU device's benchmarks, which load the GPU module as umbra does:
# building them builds it. The render throughput cases are shared with the
# CPU device's (../render_throughput.cc).

umbra_add_benchmark(umbra_gpu_benchmarks
                    SOURCES ../commit_cases.cc module_benchmark.cc
                            ../render_throughput.cc
                    DEPENDS device device::gpu)
add_dependencies(umbra_gpu_benchmarks umbra_device_gpu_backend)
