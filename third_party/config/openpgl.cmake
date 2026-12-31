# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for Open PGL (cmake -C): the path guiding library, as a shared
# library on oneTBB, without its tools. The common settings of the layer come
# from layers/deps.cmake.
#
# Open PGL learns, as an image renders, from where light reaches each part of
# the scene. A path tracer then sends more of its rays that way. The library
# runs on the CPU alone. Its API is C, with a C++ wrapper of headers only.

set(OPENPGL_BUILD_STATIC OFF CACHE BOOL "")
set(OPENPGL_BUILD_TOOLS OFF CACHE BOOL "")
set(OPENPGL_BUILD_CHECK_TOOL OFF CACHE BOOL "")

# oneTBB from the layer, so that training shares the thread pool of everything
# else in the process.
set(OPENPGL_TBB_COMPONENT tbb CACHE STRING "")

# The vector widths, as Embree's (config/embree.cmake). The caller picks one as
# it creates a device. On amd64, x86-64-v3 is the baseline, so AVX2 is the
# lowest, and the AVX-512 kernels are for the CPUs that have it. On arm64, the
# 8-wide kernels run on pairs of 128-bit NEON registers. The 4-wide kernels
# would never run.
if(UMBRA_DEPS_PROCESSOR STREQUAL "aarch64")
  set(OPENPGL_ISA_NEON OFF CACHE BOOL "")
  set(OPENPGL_ISA_NEON2X ON CACHE BOOL "")
else()
  set(OPENPGL_ISA_SSE4 OFF CACHE BOOL "")
  set(OPENPGL_ISA_AVX2 ON CACHE BOOL "")
  set(OPENPGL_ISA_AVX512 ON CACHE BOOL "")
endif()

# The experimental features are off: the radiance caches, and the guiding
# buffer in image space, which would also need Open Image Denoise. The samples
# keep their directions and radiance in full precision.
set(OPENPGL_EF_RADIANCE_CACHES OFF CACHE BOOL "")
set(OPENPGL_EF_IMAGE_SPACE_GUIDING_BUFFER OFF CACHE BOOL "")
set(OPENPGL_DIRECTION_COMPRESSION OFF CACHE BOOL "")
set(OPENPGL_RADIANCE_COMPRESSION OFF CACHE BOOL "")
