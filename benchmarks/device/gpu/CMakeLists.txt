# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The GPU device's benchmarks, which load the GPU module as umbra does:
# building them builds it.

umbra_add_benchmark(umbra_gpu_benchmarks DEPENDS device device::gpu)
add_dependencies(umbra_gpu_benchmarks umbra_device_gpu_backend)
