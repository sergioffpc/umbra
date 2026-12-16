# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Umbra. Configure through the presets in CMakePresets.json (or forge),
# inside the devcontainer: the toolchain is LLVM with libc++, compiler-rt,
# libunwind and lld, and the dependencies are found in CMAKE_PREFIX_PATH.

cmake_minimum_required(VERSION 4.2)

project(umbra VERSION 0.4.0
        DESCRIPTION "Umbra renderer"
        HOMEPAGE_URL "https://github.com/sergioffpc/umbra"
        LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(UmbraCompiler)
include(UmbraWarnings)
include(UmbraSafety)
include(UmbraSanitizers)
include(UmbraHardening)
include(UmbraCoverage)
include(UmbraBuildInfo)
include(UmbraModuleAbi)

# The Google Benchmark executables of benchmarks/. The sanitizer, coverage
# and fuzz presets turn them off, since their numbers mean nothing there;
# debug and release build them, so that they keep compiling.
option(UMBRA_BENCHMARKS "Build the benchmarks" ON)

# The fuzz targets of the parsers of bytes from the network build alone, from
# the parsers' sources, without the dependencies of a render: see
# fuzz/CMakeLists.txt.
option(UMBRA_FUZZ "Build only the fuzz targets of the network parsers" OFF)
if(UMBRA_FUZZ)
  add_subdirectory(fuzz)
  return()
endif()

include(UmbraModules)
include(UmbraCuda)

enable_testing()

add_subdirectory(src/core)
add_subdirectory(src/math)
add_subdirectory(src/device)
add_subdirectory(src/sampling)
add_subdirectory(src/spectrum)
add_subdirectory(src/camera)
add_subdirectory(src/film)
add_subdirectory(src/light)
add_subdirectory(src/material)
add_subdirectory(src/integrator)
add_subdirectory(src/ext/sodium)
add_subdirectory(src/cluster)
add_subdirectory(src/ext/json)
add_subdirectory(src/ext/mdns)
add_subdirectory(src/discovery)
add_subdirectory(src/ext/ocio)
add_subdirectory(src/ext/oiio)
add_subdirectory(src/ext/ffmpeg)
add_subdirectory(src/movie)
add_subdirectory(src/ext/oidn)
add_subdirectory(src/ext/openvdb)
add_subdirectory(src/ext/opensubdiv)
add_subdirectory(src/ext/embree)
add_subdirectory(src/device/cpu)
if(UMBRA_GPU_ENABLED)
  add_subdirectory(src/ext/cuda)
  add_subdirectory(src/ext/optix)
endif()
add_subdirectory(src/device/gpu)
add_subdirectory(src/remote)
add_subdirectory(src/render)
add_subdirectory(src/ext/usd)
add_subdirectory(src/coordinator)
add_subdirectory(src/delegate)
add_subdirectory(src/resume)
add_subdirectory(src/ext/osl)
add_subdirectory(apps/umbra)
add_subdirectory(tests)
if(UMBRA_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()

include(UmbraInstall)
