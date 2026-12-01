# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Google Benchmark benchmarks, informative only: no threshold, no gate. One
# directory per module, mirroring src/ as tests/ does, and one executable
# each (umbra_add_benchmark, in cmake/UmbraModules.cmake):
#
#   cluster/     umbra_cluster_benchmarks   the connections between machines;
#   delegate/    umbra_delegate_benchmarks  a session opened on a scene;
#   device/      umbra_device_benchmarks    the CPU device, the films' merge;
#   device/gpu/  umbra_gpu_benchmarks       the GPU device (GPU module);
#   remote/      umbra_remote_benchmarks    the coordinator, its workers;
#   umbra/       umbra_app_benchmarks       the umbra program's own parts.
#
# Every executable links umbra_benchmark_support: the synthetic scenes of
# fixtures/ and the films the merge cases fold, and the defaults of a micro
# benchmark (micro.h).

find_package(benchmark CONFIG REQUIRED)

add_library(umbra_benchmark_support STATIC micro.cc fixtures/films.cc
                                           fixtures/scenes.cc)
target_include_directories(umbra_benchmark_support
                           PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_benchmark_support PUBLIC benchmark::benchmark
                                                     umbra::core umbra::device)
# The directory the cases that write files write into, whose file system
# the context of every run names (main.cc).
target_compile_definitions(
  umbra_benchmark_support
  PUBLIC UMBRA_BENCH_TMP_DIR="${PROJECT_SOURCE_DIR}/build/bench/tmp")
umbra_apply_settings(umbra_benchmark_support)

add_library(umbra_benchmark_main OBJECT main.cc)
target_link_libraries(umbra_benchmark_main PRIVATE umbra_benchmark_support)
umbra_apply_settings(umbra_benchmark_main)

add_subdirectory(cluster)
add_subdirectory(delegate)
add_subdirectory(device)
add_subdirectory(remote)
add_subdirectory(umbra)
