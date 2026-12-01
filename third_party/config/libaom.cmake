# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for libaom (cmake -C): the shared library of the AV1
# reference encoder, which FFmpeg's libavcodec encodes umbra's movies with
# (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md), and its
# aom.pc, through which FFmpeg's configure finds it. The encoder alone: no
# decoder, applications, examples, tools, tests or docs. The common settings
# of the layer come from layers/deps.cmake.
#
# Its SIMD kernels are picked at run time for the CPU: on amd64 they are
# assembled with nasm, an Ubuntu package of the build stage of
# docker/deps.Dockerfile, which libaom ignores on arm64, whose NEON kernels
# are C. libaom is C, and throws nothing.
#
# On arm64 libaom still enables CMake's ASM language, and looks for GNU as,
# which the LLVM-only toolchain does not have: clang, whose integrated
# assembler reads the same syntax, assembles instead, as libaom itself
# chooses on macOS. On amd64 the setting is unused.

set(CONFIG_AV1_ENCODER 1 CACHE STRING "")
set(CONFIG_AV1_DECODER 0 CACHE STRING "")
set(CONFIG_AV1_HIGHBITDEPTH 1 CACHE STRING "")
set(CONFIG_RUNTIME_CPU_DETECT 1 CACHE STRING "")

set(ENABLE_APPS OFF CACHE BOOL "")
set(ENABLE_EXAMPLES OFF CACHE BOOL "")
set(ENABLE_TOOLS OFF CACHE BOOL "")
set(ENABLE_TESTS OFF CACHE BOOL "")
set(ENABLE_TESTDATA OFF CACHE BOOL "")
set(ENABLE_DOCS OFF CACHE BOOL "")
set(ENABLE_NASM ON CACHE BOOL "")

set(CMAKE_ASM_COMPILER "${CMAKE_C_COMPILER}" CACHE FILEPATH "")
