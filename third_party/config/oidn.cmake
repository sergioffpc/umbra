# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for Open Image Denoise (cmake -C): the shared core library and
# its two devices, which the core loads as modules at run time: the CPU device,
# whose kernels ISPC compiles (for aarch64 on arm64) and which runs on the
# layer's oneTBB, and, on amd64 only, the CUDA device, whose convolutions are
# CUTLASS's. Only the RT filter's weights,
# for path-traced images, without the RTLightmap filter, the apps, SYCL or
# HIP. The common settings of the layer come from layers/deps.cmake.
#
# The weights come from the nested weights submodule, in Git LFS, and
# CUTLASS from the nested external/cutlass submodule (see
# forge/checkout_submodules.py). ISPC comes from docker/toolchain.Dockerfile.

set(OIDN_STATIC_LIB OFF CACHE BOOL "")
set(OIDN_APPS OFF CACHE BOOL "")
set(OIDN_FILTER_RT ON CACHE BOOL "")
set(OIDN_FILTER_RTLIGHTMAP OFF CACHE BOOL "")
set(OIDN_INSTALL_DEPENDENCIES OFF CACHE BOOL "")

set(OIDN_DEVICE_CPU ON CACHE BOOL "")
set(OIDN_DEVICE_SYCL OFF CACHE BOOL "")
set(OIDN_DEVICE_HIP OFF CACHE BOOL "")

# The CUDA device calls the driver API only, through the driver's libcuda.so.1
# from the host: it links no CUDA runtime, so the process keeps the one the
# GPU module links statically. patches/oidn builds it for sm_120 and hands
# its own build the layer's compilers and flags. arm64 has no GPU: the CPU
# device is the only one there.
if(UMBRA_DEPS_PROCESSOR STREQUAL "aarch64")
  set(OIDN_DEVICE_CUDA OFF CACHE BOOL "")
else()
  set(OIDN_DEVICE_CUDA ON CACHE BOOL "")
  set(OIDN_DEVICE_CUDA_API Driver CACHE STRING "")
endif()

# ISPC tunes the kernels for the CPU it runs on unless --cpu names one, and
# the layer's -march does not reach it (layers/deps.cmake). On arm64 that CPU
# is the build runner's, a Neoverse with SVE, and LLVM puts SVE in the
# kernels' prologues: a CPU without it, the Apple M1 or a Neoverse N1, dies
# with SIGILL as denoising starts. ISPC knows no Neoverse and no -march; the
# Cortex-A78 has the features of umbra's arm64 baseline, Armv8.2-A with FP16,
# DotProd and RCPC (docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md),
# and adds only AES and SHA2, which the kernels do not use. OIDN's ISPC
# helper extends ISPC_ADDITIONAL_ARGS, so this reaches every kernel. On
# amd64, OIDN's targets name the ISA of each kernel it dispatches at run
# time.
if(UMBRA_DEPS_PROCESSOR STREQUAL "aarch64")
  set(ISPC_ADDITIONAL_ARGS --cpu=cortex-a78 CACHE STRING "")
endif()
