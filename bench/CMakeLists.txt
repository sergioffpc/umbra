# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Google Benchmark benchmarks, informative only: no threshold, no gate. One
# directory per module, mirroring src/ as tests/ does, and one executable
# each (umbra_add_benchmark, in cmake/UmbraModules.cmake):
#
#   network/transport/        the connections between machines;
#   network/service/          a render node's heartbeats while films cross,
#                             and what a partial film costs;
#   render/frontend/session/  a session opened on a scene;
#   device/pipeline/          the films' merge and the pass counter;
#   device/cpu/               the CPU device;
#   device/gpu/               the GPU device (GPU module).
#
# An executable is named for its directory: umbra_device_cpu_benchmarks.
# Every executable links umbra_benchmark_support: the synthetic scenes of
# fixtures/ and the films the merge cases fold, and the defaults of a micro
# benchmark (micro.h).

find_package(benchmark CONFIG REQUIRED)

add_library(umbra_benchmark_support STATIC micro.cc fixtures/films.cc
                                           fixtures/scenes.cc)
target_include_directories(umbra_benchmark_support
                           PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_benchmark_support PUBLIC benchmark::benchmark
                      umbra::base::core
                      umbra::base::machine
                      umbra::base::math
                      umbra::base::quantity
                      umbra::base::thread
                      umbra::contract::film
                      umbra::contract::prim
                      umbra::contract::product
                      umbra::device::pipeline)
# The directory the cases that write files write into, whose file system
# the context of every run names (main.cc).
target_compile_definitions(
  umbra_benchmark_support
  PUBLIC UMBRA_BENCH_TMP_DIR="${PROJECT_SOURCE_DIR}/build/bench/tmp")
umbra_apply_settings(umbra_benchmark_support)

add_library(umbra_benchmark_main OBJECT main.cc)
target_link_libraries(umbra_benchmark_main PRIVATE umbra_benchmark_support)
umbra_apply_settings(umbra_benchmark_main)

add_subdirectory(network/transport)
add_subdirectory(network/service)
add_subdirectory(render/backend/guiding)
add_subdirectory(render/frontend/session)
add_subdirectory(device/pipeline)
add_subdirectory(device/cpu)
if(UMBRA_GPU_ENABLED)
  add_subdirectory(device/gpu)
endif()
