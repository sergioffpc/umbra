# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Layer "deps": the libraries umbra builds against (GoogleTest, Google
# Benchmark, oneTBB, Embree, OpenQMC, Imath, OpenEXR, OpenSubdiv, yaml-cpp,
# pystring, OpenColorIO, MaterialX, {fmt}, robin-map, nlohmann/json,
# mjansson/mdns, Abseil, RE2, libtiff, pugixml, Ptex, OpenImageIO, OpenVDB,
# OSL, Alembic, OpenUSD, Open Image Denoise, Open PGL, libaom, FFmpeg,
# libsodium and FuzzTest), built with the toolchain image's clang.
# Every dependency is a Release shared library without LTO, against libc++,
# for umbra's target CPU, without exceptions where the project allows it,
# and finds the libraries next to it through RUNPATH ($ORIGIN).
#
# Every dependency also exports its compile database. The last step of the
# layer runs clangd-indexer over all of them and writes one static clangd
# index to <prefix>/share/clangd/deps.idx. The index records the absolute
# paths the sources were compiled from, so configure the dependency build from a
# copy of third_party/ that stays in the image, under the install prefix
# (docker/deps.Dockerfile uses <prefix>/src):
#
#   cmake -S <prefix>/src -B <build> -G Ninja -DUMBRA_LAYER=deps \
#         -DCMAKE_INSTALL_PREFIX=<prefix>
#   cmake --build <build> --target layer-deps

# The target CPU of every dependency, umbra's own (cmake/UmbraCompiler.cmake,
# docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md), by the processor
# the layer is built on: -march=x86-64-v3 on amd64,
# -march=armv8.2-a+fp16+dotprod+rcpc on arm64.
# The flag reaches the C, C++ and CUDA host compilers only: ISPC, which
# compiles Open Image Denoise's CPU kernels, tunes for the build machine
# unless it gets its own --cpu (config/oidn.cmake), and
# python3 -m forge audit --no-sve checks that the arm64 image holds no SVE
# that a CPU of the baseline would trip on.
# The layer also hands the processor to config/<dependency>.cmake, as
# UMBRA_DEPS_PROCESSOR, for the options that differ: an initial cache runs
# before its project knows CMAKE_SYSTEM_PROCESSOR.
#
# The dependencies with CUDA code are built with it on both architectures:
# the GPU module is (docs/adr/0062-gpu-devices-on-both-architectures.md).
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
  set(umbra_deps_arch_flag -march=x86-64-v3)
elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
  set(umbra_deps_arch_flag -march=armv8.2-a+fp16+dotprod+rcpc)
else()
  message(FATAL_ERROR
          "the deps layer targets x86_64 and aarch64 only (found "
          "${CMAKE_SYSTEM_PROCESSOR})")
endif()

find_program(UMBRA_CLANGD_INDEXER clangd-indexer REQUIRED)

# hwloc, an Ubuntu package (libhwloc-dev), for oneTBB's libtbbbind.
find_library(UMBRA_HWLOC_LIBRARY hwloc REQUIRED)
find_path(UMBRA_HWLOC_INCLUDE_DIR hwloc.h REQUIRED)
set(umbra_deps_hwloc_args
  "-DCMAKE_HWLOC_2_5_LIBRARY_PATH=${UMBRA_HWLOC_LIBRARY}"
  "-DCMAKE_HWLOC_2_5_INCLUDE_PATH=${UMBRA_HWLOC_INCLUDE_DIR}")

# libdeflate and zstd, Ubuntu packages (libdeflate-dev, libzstd-dev), for
# OpenEXR, which finds them itself but falls back to vendored copies without
# a word when they are missing: requiring them here makes that an error.
find_library(UMBRA_DEFLATE_LIBRARY deflate REQUIRED)
find_path(UMBRA_DEFLATE_INCLUDE_DIR libdeflate.h REQUIRED)
find_library(UMBRA_ZSTD_LIBRARY zstd REQUIRED)
find_path(UMBRA_ZSTD_INCLUDE_DIR zstd.h REQUIRED)

# nvcc, for the dependencies with CUDA code, as cmake/UmbraCuda.cmake sets it
# up for the GPU module: clang and libc++ as the host compiler, which nvcc
# does not support yet, and sm_120 SASS only.
find_program(UMBRA_NVCC nvcc HINTS "$ENV{CUDAToolkit_ROOT}/bin" /opt/cuda/bin
             REQUIRED)
set(umbra_deps_cuda_args
  "-DCMAKE_CUDA_COMPILER=${UMBRA_NVCC}"
  "-DCMAKE_CUDA_HOST_COMPILER=${CMAKE_CXX_COMPILER}"
  "-DCMAKE_CUDA_FLAGS=-allow-unsupported-compiler -Xcompiler=-stdlib=libc++ -Xcompiler=${umbra_deps_arch_flag}"
  -DCMAKE_CUDA_ARCHITECTURES=120-real)

# Settings shared by every dependency of the layer; config/<dependency>.cmake
# adds the project's own options.
set(umbra_deps_cmake_args
  -DBUILD_SHARED_LIBS=ON
  -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF
  "-DCMAKE_C_FLAGS=${umbra_deps_arch_flag}"
  "-DCMAKE_CXX_FLAGS=${umbra_deps_arch_flag} -stdlib=libc++"
  -DCMAKE_SHARED_LINKER_FLAGS=-Wl,--enable-new-dtags
  -DCMAKE_EXE_LINKER_FLAGS=-Wl,--enable-new-dtags
  -DCMAKE_INSTALL_LIBDIR=lib
  "-DCMAKE_INSTALL_RPATH=$ORIGIN"
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
  "-DUMBRA_DEPS_PROCESSOR=${CMAKE_SYSTEM_PROCESSOR}")

# ccache, when the build has it (the deps image build does, see
# docker/deps.Dockerfile): every compiler of every dependency runs through it.
# The compile databases leave the launcher out.
find_program(UMBRA_CCACHE ccache)
if(UMBRA_CCACHE)
  list(APPEND umbra_deps_cmake_args
    "-DCMAKE_C_COMPILER_LAUNCHER=${UMBRA_CCACHE}"
    "-DCMAKE_CXX_COMPILER_LAUNCHER=${UMBRA_CCACHE}"
    "-DCMAKE_CUDA_COMPILER_LAUNCHER=${UMBRA_CCACHE}")
endif()

# Dependencies that build against another dependency of the layer find it in
# the install prefix (under the staging directory when there is one). Each
# comes after the ones it depends on, which ExternalProject must already know.
set(umbra_deps googletest benchmark oneTBB embree openqmc Imath openexr OpenSubdiv
  yaml-cpp pystring OpenColorIO fmt robin-map json mdns abseil-cpp re2 libtiff
  pugixml ptex OpenImageIO openvdb OpenShadingLanguage MaterialX alembic OpenUSD
  oidn openpgl libaom)
set(umbra_deps_depends_embree oneTBB)
set(umbra_deps_depends_re2 abseil-cpp)
set(umbra_deps_depends_openexr oneTBB Imath)
set(umbra_deps_depends_OpenColorIO yaml-cpp pystring Imath)
# MaterialX compiles its standard library to .oso with OSL's oslc.
set(umbra_deps_depends_MaterialX OpenColorIO OpenShadingLanguage)
set(umbra_deps_depends_OpenImageIO
  oneTBB Imath openexr OpenColorIO fmt robin-map libtiff pugixml ptex)
set(umbra_deps_depends_OpenSubdiv oneTBB)
set(umbra_deps_depends_openvdb oneTBB Imath)
set(umbra_deps_depends_OpenShadingLanguage Imath OpenImageIO pugixml robin-map)
set(umbra_deps_depends_alembic Imath)
# OpenUSD's usdAbc file format plugin links Alembic.
set(umbra_deps_depends_OpenUSD
  oneTBB Imath OpenSubdiv MaterialX OpenShadingLanguage OpenImageIO alembic)
set(umbra_deps_args_oneTBB ${umbra_deps_hwloc_args})
# Open Image Denoise's CPU device runs on oneTBB; its CUDA device is a build of
# its own, to which patches/oidn hands the CUDA settings.
set(umbra_deps_depends_oidn oneTBB)
set(umbra_deps_depends_openpgl oneTBB)
set(umbra_deps_args_OpenSubdiv ${umbra_deps_cuda_args})
set(umbra_deps_args_openvdb ${umbra_deps_cuda_args})
set(umbra_deps_args_oidn ${umbra_deps_cuda_args})
# OSL compiles its CUDA with the toolchain's clang, not nvcc: it only needs
# the toolkit's location.
cmake_path(GET UMBRA_NVCC PARENT_PATH umbra_deps_cuda_bin)
cmake_path(GET umbra_deps_cuda_bin PARENT_PATH umbra_deps_cuda_root)
set(umbra_deps_args_OpenShadingLanguage
  "-DCUDA_TOOLKIT_ROOT_DIR=${umbra_deps_cuda_root}")
foreach(dependency IN LISTS umbra_deps)
  umbra_add_dependency(${dependency}
    DEPENDS ${umbra_deps_depends_${dependency}}
    CMAKE_ARGS
      ${umbra_deps_cmake_args}
      "-DCMAKE_PREFIX_PATH=${UMBRA_STAGING_DIR}${CMAKE_INSTALL_PREFIX}"
      ${umbra_deps_args_${dependency}}
      -C "${CMAKE_CURRENT_LIST_DIR}/../config/${dependency}.cmake")
endforeach()

# FFmpeg, whose build is its own configure script and make, not CMake: its
# configure step is config/FFmpeg.cmake, which holds its options, and its
# build and install run make (an Ubuntu package of the build stage, as is
# nasm; pkg-config comes from the toolchain image). It is built as the dependencies above are, from the
# source in third_party/FFmpeg patched by patches/FFmpeg, in its own build
# tree, against the layer's libaom, but without ccache: configure tells the
# compiler's kind from the command it is given, which a launcher in front
# would hide. It writes no compile database, and stays out of the clangd
# index below.
#
# The dependencies built with make, FFmpeg and libsodium below, share its
# jobs, one per logical core, and the environment of its install, which
# stages it under the staging directory when there is one.
find_program(UMBRA_MAKE make REQUIRED)
cmake_host_system_information(RESULT umbra_make_jobs
                              QUERY NUMBER_OF_LOGICAL_CORES)
set(umbra_make_install_env "")
if(UMBRA_STAGING_DIR)
  set(umbra_make_install_env "DESTDIR=${UMBRA_STAGING_DIR}")
endif()
if(UMBRA_BUILD_CACHE_DIR)
  set(umbra_ffmpeg_binary_dir "${UMBRA_BUILD_CACHE_DIR}/FFmpeg")
else()
  set(umbra_ffmpeg_binary_dir "${CMAKE_CURRENT_BINARY_DIR}/FFmpeg")
endif()
ExternalProject_Add(FFmpeg
  SOURCE_DIR "${UMBRA_THIRD_PARTY_DIR}/FFmpeg"
  BINARY_DIR "${umbra_ffmpeg_binary_dir}"
  STAMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/stamps/FFmpeg"
  TMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/tmp/FFmpeg"
  DOWNLOAD_COMMAND ""
  UPDATE_COMMAND ""
  PATCH_COMMAND ${CMAKE_COMMAND}
                "-DSOURCE_DIR=${UMBRA_THIRD_PARTY_DIR}/FFmpeg"
                "-DPATCH_DIR=${UMBRA_THIRD_PARTY_DIR}/patches/FFmpeg"
                -P "${UMBRA_THIRD_PARTY_DIR}/cmake/ApplyPatches.cmake"
  CONFIGURE_COMMAND ${CMAKE_COMMAND}
                    "-DSOURCE_DIR=<SOURCE_DIR>"
                    "-DPREFIX=${CMAKE_INSTALL_PREFIX}"
                    "-DSTAGING_DIR=${UMBRA_STAGING_DIR}"
                    "-DC_COMPILER=${CMAKE_C_COMPILER}"
                    "-DAR=${CMAKE_AR}"
                    "-DRANLIB=${CMAKE_RANLIB}"
                    "-DNM=${CMAKE_NM}"
                    "-DARCH_FLAG=${umbra_deps_arch_flag}"
                    -P "${CMAKE_CURRENT_LIST_DIR}/../config/FFmpeg.cmake"
  BUILD_COMMAND ${UMBRA_MAKE} -j${umbra_make_jobs}
  INSTALL_COMMAND ${CMAKE_COMMAND} -E env ${umbra_make_install_env}
                  ${UMBRA_MAKE} install
  DEPENDS libaom
  EXCLUDE_FROM_ALL TRUE
  USES_TERMINAL_CONFIGURE TRUE
  USES_TERMINAL_BUILD TRUE
  USES_TERMINAL_INSTALL TRUE)
# Its options are in that script, so a change to it configures FFmpeg again.
ExternalProject_Add_StepDependencies(FFmpeg configure
  "${CMAKE_CURRENT_LIST_DIR}/../config/FFmpeg.cmake")

# libsodium, whose build is its own configure script and make, as FFmpeg's:
# its configure step is config/libsodium.cmake, which holds its options. It
# is the configure script of the release tarball, which the release tag
# carries, so the build needs no autotools; maintainer mode, off by default,
# keeps make from regenerating it from the checkout's timestamps. It builds
# in its own tree, out of the source, and without ccache, which would save
# little: the whole library compiles in seconds. It writes no compile
# database, and stays out of the clangd index below.
find_program(UMBRA_LLD ld.lld REQUIRED)
if(UMBRA_BUILD_CACHE_DIR)
  set(umbra_sodium_binary_dir "${UMBRA_BUILD_CACHE_DIR}/libsodium")
else()
  set(umbra_sodium_binary_dir "${CMAKE_CURRENT_BINARY_DIR}/libsodium")
endif()
ExternalProject_Add(libsodium
  SOURCE_DIR "${UMBRA_THIRD_PARTY_DIR}/libsodium"
  BINARY_DIR "${umbra_sodium_binary_dir}"
  STAMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/stamps/libsodium"
  TMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/tmp/libsodium"
  DOWNLOAD_COMMAND ""
  UPDATE_COMMAND ""
  PATCH_COMMAND ${CMAKE_COMMAND}
                "-DSOURCE_DIR=${UMBRA_THIRD_PARTY_DIR}/libsodium"
                "-DPATCH_DIR=${UMBRA_THIRD_PARTY_DIR}/patches/libsodium"
                -P "${UMBRA_THIRD_PARTY_DIR}/cmake/ApplyPatches.cmake"
  CONFIGURE_COMMAND ${CMAKE_COMMAND}
                    "-DSOURCE_DIR=<SOURCE_DIR>"
                    "-DPREFIX=${CMAKE_INSTALL_PREFIX}"
                    "-DC_COMPILER=${CMAKE_C_COMPILER}"
                    "-DAR=${CMAKE_AR}"
                    "-DRANLIB=${CMAKE_RANLIB}"
                    "-DNM=${CMAKE_NM}"
                    "-DLD=${UMBRA_LLD}"
                    "-DARCH_FLAG=${umbra_deps_arch_flag}"
                    -P "${CMAKE_CURRENT_LIST_DIR}/../config/libsodium.cmake"
  BUILD_COMMAND ${UMBRA_MAKE} -j${umbra_make_jobs}
  INSTALL_COMMAND ${CMAKE_COMMAND} -E env ${umbra_make_install_env}
                  ${UMBRA_MAKE} install
  EXCLUDE_FROM_ALL TRUE
  USES_TERMINAL_CONFIGURE TRUE
  USES_TERMINAL_BUILD TRUE
  USES_TERMINAL_INSTALL TRUE)
ExternalProject_Add_StepDependencies(libsodium configure
  "${CMAKE_CURRENT_LIST_DIR}/../config/libsodium.cmake")

# FuzzTest, the property-testing framework of umbra's tests, which only
# tests link. Its CMake build is meant to be added to the project that uses
# it and installs nothing, so its project is layers/deps/fuzztest/, which
# adds the source in third_party/fuzztest, patched by patches/fuzztest, and
# installs the libraries of its unit-test mode with a CMake package. It
# builds against the layer's Abseil, GoogleTest and RE2, and reads the
# headers of RE2 that RE2 does not install from its source.
if(UMBRA_BUILD_CACHE_DIR)
  set(umbra_fuzztest_binary_dir "${UMBRA_BUILD_CACHE_DIR}/fuzztest")
else()
  set(umbra_fuzztest_binary_dir "${CMAKE_CURRENT_BINARY_DIR}/fuzztest")
endif()
set(umbra_fuzztest_install_env "")
if(UMBRA_STAGING_DIR)
  set(umbra_fuzztest_install_env "DESTDIR=${UMBRA_STAGING_DIR}")
endif()
ExternalProject_Add(fuzztest
  SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/deps/fuzztest"
  BINARY_DIR "${umbra_fuzztest_binary_dir}"
  STAMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/stamps/fuzztest"
  TMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/tmp/fuzztest"
  DOWNLOAD_COMMAND ""
  UPDATE_COMMAND ""
  PATCH_COMMAND ${CMAKE_COMMAND}
                "-DSOURCE_DIR=${UMBRA_THIRD_PARTY_DIR}/fuzztest"
                "-DPATCH_DIR=${UMBRA_THIRD_PARTY_DIR}/patches/fuzztest"
                -P "${UMBRA_THIRD_PARTY_DIR}/cmake/ApplyPatches.cmake"
  CMAKE_GENERATOR "${CMAKE_GENERATOR}"
  CMAKE_ARGS
    "-DCMAKE_BUILD_TYPE=Release"
    "-DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}"
    "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DCMAKE_AR=${CMAKE_AR}"
    "-DCMAKE_RANLIB=${CMAKE_RANLIB}"
    ${umbra_deps_cmake_args}
    "-DCMAKE_PREFIX_PATH=${UMBRA_STAGING_DIR}${CMAKE_INSTALL_PREFIX}"
    "-DFUZZTEST_SOURCE_DIR=${UMBRA_THIRD_PARTY_DIR}/fuzztest"
    "-DRE2_SOURCE_DIR=${UMBRA_THIRD_PARTY_DIR}/re2"
    -C "${CMAKE_CURRENT_LIST_DIR}/../config/fuzztest.cmake"
  INSTALL_COMMAND ${CMAKE_COMMAND} -E env ${umbra_fuzztest_install_env}
                  ${CMAKE_COMMAND} --install <BINARY_DIR>
  DEPENDS abseil-cpp googletest re2
  LIST_SEPARATOR |
  EXCLUDE_FROM_ALL TRUE
  USES_TERMINAL_CONFIGURE TRUE
  USES_TERMINAL_BUILD TRUE
  USES_TERMINAL_INSTALL TRUE)

# The environment of the installs into <prefix>/tsan below, which stages them
# under the staging directory when there is one.
set(umbra_tsan_install_env "")
if(UMBRA_STAGING_DIR)
  set(umbra_tsan_install_env "DESTDIR=${UMBRA_STAGING_DIR}")
endif()

# A second libtbb, instrumented with ThreadSanitizer, for the tsan preset of
# umbra, in its own prefix <prefix>/tsan (include/, lib/, lib/cmake/TBB/).
# ThreadSanitizer cannot see the synchronization of an uninstrumented libtbb,
# and the races it then reports are in oneTBB's inline code, compiled into
# umbra, where no suppression can tell them from umbra's own races. The
# library leaves the ThreadSanitizer runtime to the executable, so only an
# instrumented program can load it. oneTBB's TBB_SANITIZE option is not used:
# it adds GCC's -Wno-tsan, which fails its own flag check under clang.
#
# It is a step of the oneTBB project, a second build tree of the same patched
# source, so that the shared dependency helpers (an input of every layer)
# stay as they are.
ExternalProject_Get_Property(oneTBB BINARY_DIR)
set(umbra_tbb_tsan_dir "${BINARY_DIR}-tsan")
ExternalProject_Add_Step(oneTBB tsan
  COMMENT "Building the ThreadSanitizer libtbb"
  COMMAND ${CMAKE_COMMAND} -S <SOURCE_DIR> -B "${umbra_tbb_tsan_dir}"
          -G "${CMAKE_GENERATOR}"
          -DCMAKE_BUILD_TYPE=Release
          "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
          "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
          "-DCMAKE_AR=${CMAKE_AR}"
          "-DCMAKE_RANLIB=${CMAKE_RANLIB}"
          ${umbra_deps_cmake_args}
          "-DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}/tsan"
          "-DCMAKE_C_FLAGS=${umbra_deps_arch_flag} -fsanitize=thread"
          "-DCMAKE_CXX_FLAGS=${umbra_deps_arch_flag} -stdlib=libc++ -fsanitize=thread"
          "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,--enable-new-dtags -fsanitize=thread"
          -DCMAKE_EXPORT_COMPILE_COMMANDS=OFF
          ${umbra_deps_hwloc_args}
          -C "${CMAKE_CURRENT_LIST_DIR}/../config/oneTBB.cmake"
  COMMAND ${CMAKE_COMMAND} --build "${umbra_tbb_tsan_dir}"
  COMMAND ${CMAKE_COMMAND} -E env ${umbra_tsan_install_env}
          ${CMAKE_COMMAND} --install "${umbra_tbb_tsan_dir}"
  DEPENDEES install
  USES_TERMINAL TRUE)

# A second libembree4, instrumented with ThreadSanitizer, in the same prefix
# <prefix>/tsan (lib/, include/embree4/, lib/cmake/embree-<version>/), built
# against the libtbb above, which RUNPATH $ORIGIN finds next to it. Embree's
# BVH builds run on oneTBB tasks through oneTBB's inline code, compiled into
# libembree4: uninstrumented, the waits that order a build's tasks are
# invisible, and TSan reports races on the task group contexts and wait
# contexts the builds keep on a pool thread's stack, against whatever umbra
# runs next on that thread. Instrumented, TSan sees those waits.
#
# Like the libtbb above, it leaves the ThreadSanitizer runtime to the
# executable. Embree links with --no-undefined, which would refuse the
# runtime's symbols: -z undefs, at the end of the link line where the
# standard libraries go, comes after it and lifts it.
#
# It is a step of the embree project, as the libtbb above is of oneTBB's,
# and runs after oneTBB's whole project, that step included.
ExternalProject_Get_Property(embree BINARY_DIR)
set(umbra_embree_tsan_dir "${BINARY_DIR}-tsan")
ExternalProject_Add_Step(embree tsan
  COMMENT "Building the ThreadSanitizer libembree4"
  COMMAND ${CMAKE_COMMAND} -S <SOURCE_DIR> -B "${umbra_embree_tsan_dir}"
          -G "${CMAKE_GENERATOR}"
          -DCMAKE_BUILD_TYPE=Release
          "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
          "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
          "-DCMAKE_AR=${CMAKE_AR}"
          "-DCMAKE_RANLIB=${CMAKE_RANLIB}"
          ${umbra_deps_cmake_args}
          "-DCMAKE_PREFIX_PATH=${UMBRA_STAGING_DIR}${CMAKE_INSTALL_PREFIX}/tsan"
          "-DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}/tsan"
          "-DCMAKE_C_FLAGS=${umbra_deps_arch_flag} -fsanitize=thread"
          "-DCMAKE_CXX_FLAGS=${umbra_deps_arch_flag} -stdlib=libc++ -fsanitize=thread"
          "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,--enable-new-dtags -fsanitize=thread"
          "-DCMAKE_CXX_STANDARD_LIBRARIES=-Wl,-z,undefs"
          -DCMAKE_EXPORT_COMPILE_COMMANDS=OFF
          -C "${CMAKE_CURRENT_LIST_DIR}/../config/embree.cmake"
  COMMAND ${CMAKE_COMMAND} --build "${umbra_embree_tsan_dir}"
  COMMAND ${CMAKE_COMMAND} -E env ${umbra_tsan_install_env}
          ${CMAKE_COMMAND} --install "${umbra_embree_tsan_dir}"
  DEPENDEES install
  USES_TERMINAL TRUE)

# A second libopenpgl, instrumented with ThreadSanitizer, in the same prefix
# <prefix>/tsan (lib/, include/openpgl/, lib/cmake/openpgl-<version>/), built
# against the libtbb above, which RUNPATH $ORIGIN finds next to it. Open PGL
# trains a field on oneTBB tasks, through the parallel loops of Embree's
# tasking code that it carries, inlined into libopenpgl: uninstrumented, the
# waits that order those tasks are invisible, and TSan reports races on the
# task group contexts that the training keeps on the caller's stack, as it
# does for Embree's builds. Instrumented, TSan sees those waits.
#
# Like the libtbb above, it leaves the ThreadSanitizer runtime to the
# executable. It is a step of the openpgl project, and runs after oneTBB's
# whole project, that step included.
ExternalProject_Get_Property(openpgl BINARY_DIR)
set(umbra_openpgl_tsan_dir "${BINARY_DIR}-tsan")
ExternalProject_Add_Step(openpgl tsan
  COMMENT "Building the ThreadSanitizer libopenpgl"
  COMMAND ${CMAKE_COMMAND} -S <SOURCE_DIR> -B "${umbra_openpgl_tsan_dir}"
          -G "${CMAKE_GENERATOR}"
          -DCMAKE_BUILD_TYPE=Release
          "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
          "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
          "-DCMAKE_AR=${CMAKE_AR}"
          "-DCMAKE_RANLIB=${CMAKE_RANLIB}"
          ${umbra_deps_cmake_args}
          "-DCMAKE_PREFIX_PATH=${UMBRA_STAGING_DIR}${CMAKE_INSTALL_PREFIX}/tsan"
          "-DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX}/tsan"
          "-DCMAKE_C_FLAGS=${umbra_deps_arch_flag} -fsanitize=thread"
          "-DCMAKE_CXX_FLAGS=${umbra_deps_arch_flag} -stdlib=libc++ -fsanitize=thread"
          "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,--enable-new-dtags -fsanitize=thread"
          -DCMAKE_EXPORT_COMPILE_COMMANDS=OFF
          -C "${CMAKE_CURRENT_LIST_DIR}/../config/openpgl.cmake"
  COMMAND ${CMAKE_COMMAND} --build "${umbra_openpgl_tsan_dir}"
  COMMAND ${CMAKE_COMMAND} -E env ${umbra_tsan_install_env}
          ${CMAKE_COMMAND} --install "${umbra_openpgl_tsan_dir}"
  DEPENDEES install
  USES_TERMINAL TRUE)

# The static clangd index over all dependency sources. It is rebuilt whenever
# the layer is.
#
# A header-only dependency compiles nothing and so writes no compile database.
# The layer writes one for it instead, with an entry per header (.h or .hpp)
# under the directory named by umbra_deps_headers_<name>, each parsed as a C++
# header with the flags umbra compiles it with.
set(umbra_deps_index "${UMBRA_STAGING_DIR}${CMAKE_INSTALL_PREFIX}/share/clangd/deps.idx")
set(umbra_deps_header_only openqmc robin-map json mdns)
set(umbra_deps_headers_openqmc include)
set(umbra_deps_headers_robin-map include)
set(umbra_deps_headers_json include)
set(umbra_deps_headers_mdns .)
set(umbra_deps_databases "")
foreach(dependency IN LISTS umbra_deps fuzztest)
  if(NOT dependency IN_LIST umbra_deps_header_only)
    ExternalProject_Get_Property(${dependency} BINARY_DIR)
    list(APPEND umbra_deps_databases "${BINARY_DIR}/compile_commands.json")
    continue()
  endif()
  ExternalProject_Get_Property(${dependency} SOURCE_DIR)
  set(include_dir "${SOURCE_DIR}/${umbra_deps_headers_${dependency}}")
  file(GLOB_RECURSE headers LIST_DIRECTORIES false "${include_dir}/*.h"
       "${include_dir}/*.hpp")
  list(SORT headers)
  set(entries "")
  foreach(header IN LISTS headers)
    if(NOT entries STREQUAL "")
      string(APPEND entries ",\n")
    endif()
    string(APPEND entries
      "  {\"directory\": \"${include_dir}\", \"file\": \"${header}\", "
      "\"arguments\": [\"${CMAKE_CXX_COMPILER}\", \"-std=c++23\", "
      "\"${umbra_deps_arch_flag}\", \"-stdlib=libc++\", "
      "\"-I${include_dir}\", \"-x\", \"c++-header\", "
      "\"-fsyntax-only\", \"${header}\"]}")
  endforeach()
  set(database "${CMAKE_CURRENT_BINARY_DIR}/clangd-headers/${dependency}/compile_commands.json")
  file(WRITE "${database}" "[\n${entries}\n]\n")
  list(APPEND umbra_deps_databases "${database}")
endforeach()
list(JOIN umbra_deps_databases "|" umbra_deps_databases)
add_custom_target(deps-clangd-index
  COMMAND ${CMAKE_COMMAND}
          "-DINDEXER=${UMBRA_CLANGD_INDEXER}"
          "-DDATABASES=${umbra_deps_databases}"
          "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/clangd-index"
          "-DOUTPUT=${umbra_deps_index}"
          -P "${UMBRA_THIRD_PARTY_DIR}/layers/deps/BuildClangdIndex.cmake"
  COMMENT "Indexing the dependency sources for clangd"
  USES_TERMINAL
  VERBATIM)
add_dependencies(deps-clangd-index ${umbra_deps} fuzztest)

umbra_add_layer(deps DEPENDENCIES ${umbra_deps} FFmpeg libsodium fuzztest
                deps-clangd-index)
