# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_benchmark(umbra_device_benchmarks
                    SOURCES commit_cases.cc cpu_device_benchmark.cc
                            device_benchmark.cc render_throughput.cc
                    DEPENDS device device::cpu ext::embree)

if(UMBRA_GPU_ENABLED)
  add_subdirectory(gpu)
endif()
