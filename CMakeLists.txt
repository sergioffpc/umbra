# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Umbra. Configure through the presets in CMakePresets.json (or forge),
# inside the devcontainer: the toolchain is LLVM with libc++, compiler-rt,
# libunwind and lld, and the dependencies are found in CMAKE_PREFIX_PATH.

cmake_minimum_required(VERSION 4.2)

project(umbra VERSION 0.6.1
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

# The Google Benchmark executables of bench/. The sanitizer, coverage
# and fuzz presets turn them off, since their numbers mean nothing there;
# debug and release build them, so that they keep compiling.
option(UMBRA_BENCHMARKS "Build the benchmarks" ON)

# The fuzz targets of umbra's own parsers build alone, from
# the parsers' sources, without the dependencies of a render: see
# fuzz/CMakeLists.txt.
option(UMBRA_FUZZ "Build only the fuzz targets of umbra's own parsers" OFF)
if(UMBRA_FUZZ)
  add_subdirectory(fuzz)
  return()
endif()

include(UmbraModules)
include(UmbraPrecompiledHeaders)
include(UmbraCuda)

enable_testing()

# The modules, each after the modules it depends on: base, contract, the
# render backend, network, device, coordinator, the render frontend.
add_subdirectory(src/base/core)
add_subdirectory(src/base/colorimetry)
add_subdirectory(src/base/diagnostic)
add_subdirectory(src/base/quantity)
add_subdirectory(src/base/identity)
add_subdirectory(src/base/thread)
add_subdirectory(src/base/machine)
add_subdirectory(src/base/math)
add_subdirectory(src/base/bridge/sodium)
add_subdirectory(src/base/bridge/json)
add_subdirectory(src/base/bridge/mdns)
add_subdirectory(src/base/bridge/ocio)
add_subdirectory(src/base/bridge/oiio)
add_subdirectory(src/base/bridge/ffmpeg)
add_subdirectory(src/base/bridge/oidn)
add_subdirectory(src/base/bridge/openpgl)
add_subdirectory(src/base/bridge/openvdb)
add_subdirectory(src/base/bridge/opensubdiv)
add_subdirectory(src/base/bridge/embree)
add_subdirectory(src/base/bridge/usd)
add_subdirectory(src/base/bridge/osl)
add_subdirectory(src/contract/prim)
add_subdirectory(src/contract/metric)
add_subdirectory(src/contract/product)
add_subdirectory(src/contract/stage_identity)
add_subdirectory(src/contract/stage_digest)
add_subdirectory(src/contract/film)
add_subdirectory(src/contract/pass)
add_subdirectory(src/render/backend/sampler)
add_subdirectory(src/render/backend/density)
add_subdirectory(src/render/backend/spectrum)
add_subdirectory(src/render/backend/camera)
add_subdirectory(src/render/backend/pixel)
add_subdirectory(src/render/backend/light)
add_subdirectory(src/render/backend/material)
add_subdirectory(src/render/backend/guiding)
add_subdirectory(src/render/backend/integrator)
add_subdirectory(src/network/discovery)
add_subdirectory(src/network/transport)
add_subdirectory(src/network/protocol)
add_subdirectory(src/network/service)
add_subdirectory(src/device/memory)
add_subdirectory(src/device/validation)
add_subdirectory(src/device/pipeline)
add_subdirectory(src/device/cpu)
if(UMBRA_GPU_ENABLED)
  add_subdirectory(src/base/bridge/cuda)
  add_subdirectory(src/base/bridge/optix)
endif()
add_subdirectory(src/device/gpu)
add_subdirectory(src/coordinator/directory)
add_subdirectory(src/coordinator/image)
add_subdirectory(src/coordinator/checkpoint)
add_subdirectory(src/coordinator/run)
add_subdirectory(src/render/frontend/ies)
add_subdirectory(src/render/frontend/scene)
add_subdirectory(src/render/frontend/subdivision)
add_subdirectory(src/render/frontend/delegate)
add_subdirectory(src/render/frontend/commit)
add_subdirectory(src/render/frontend/session)
add_subdirectory(src/movie)
add_subdirectory(src/denoise)
add_subdirectory(apps/umbra)
add_subdirectory(tests)
if(UMBRA_BENCHMARKS)
  add_subdirectory(bench)
endif()

include(UmbraInstall)
