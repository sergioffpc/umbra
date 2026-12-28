# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The libFuzzer targets of umbra's own parsers of bytes from outside the
# build, built only with UMBRA_FUZZ, which builds nothing else (see the
# top-level CMakeLists.txt). Three parse bytes from the network:
#
#   mdns_records_fuzzer        the mDNS records decoder of
#                              src/base/bridge/mdns;
#   cluster_connection_fuzzer  the framing and the handshake of
#                              src/network/transport;
#   remote_protocol_fuzzer     the decoders of the messages of a run, of
#                              src/network/protocol/protocol.cc;
#
# and three parse files:
#
#   ies_profile_fuzzer         the photometry of an IES profile, of
#                              src/render/frontend/ies/ies_photometry.cc;
#   ies_tilt_fuzzer            its TILT data, of
#                              src/render/frontend/ies/ies_tilt.cc;
#   checkpoint_fuzzer          the parts of a run's checkpoint, of
#                              src/coordinator/checkpoint/resume.cc;
#
# and umbra_fuzz_seeds writes their seed corpora, corpus/<target>/ (the
# fuzz-seeds target runs it).
#
# Each target compiles its parser's sources itself, so that the parsers need
# only Imath, mjansson/mdns, the header-only OpenQMC, for what includes the
# sampler's headers, and a few of OpenUSD's sources, those of its IES parser,
# not the dependencies of a render: a checkpoint's parts come from a file in
# memory (memory_exr.h), not from OpenImageIO. Two builds configure it:
#
#   the fuzz preset           umbra's toolchain and settings, with the
#                             sanitizers of the asan preset (UMBRA_SANITIZER
#                             address) and libFuzzer's coverage
#                             instrumentation;
#   .clusterfuzzlite/build.sh ClusterFuzzLite's toolchain, whose sanitizer
#                             and instrumentation flags come in
#                             CMAKE_CXX_FLAGS and its engine in
#                             UMBRA_FUZZ_ENGINE (UMBRA_SANITIZER empty).
#
# Both compile with libc++ in its debug hardening mode, which checks every
# bound and precondition it can, so that an out-of-bounds access through
# std::span or std::vector stops the run even where a sanitizer would not
# see it.

find_package(Imath 3.2 CONFIG REQUIRED)
find_package(mdns 1 CONFIG REQUIRED)
find_package(OpenQMC CONFIG REQUIRED)

# mdns.h, next to the package under the prefix's include/: the package's
# target names no include directory.
cmake_path(GET mdns_DIR PARENT_PATH umbra_mdns_share)
cmake_path(GET umbra_mdns_share PARENT_PATH umbra_mdns_share)
cmake_path(GET umbra_mdns_share PARENT_PATH umbra_mdns_prefix)
find_path(UMBRA_MDNS_INCLUDE_DIR mdns.h HINTS "${umbra_mdns_prefix}/include"
          NO_DEFAULT_PATH REQUIRED)

# The source tree of OpenUSD, whose IES parser, pxrIES, umbra compiles: the
# dependency prefix keeps it in src/OpenUSD/ (see
# src/render/frontend/ies/CMakeLists.txt), and ClusterFuzzLite's build names
# its own.
find_path(UMBRA_OPENUSD_SOURCE_DIR pxr/pxr.h.in
          PATH_SUFFIXES src/OpenUSD
          NO_DEFAULT_PATH PATHS ${CMAKE_PREFIX_PATH} ENV CMAKE_PREFIX_PATH
          REQUIRED)

set(UMBRA_FUZZ_ENGINE "-fsanitize=fuzzer" CACHE STRING
    "Link flags of the fuzzing engine, which provides main()")

if(UMBRA_SANITIZER STREQUAL "address")
  set(umbra_fuzz_compile_flags
    ${UMBRA_SANITIZE_FLAGS} ${UMBRA_SANITIZE_COMPILE_FLAGS}
    -fsanitize=fuzzer-no-link
    # The optimization of ClusterFuzzLite's builds: fast enough to run many
    # inputs per second, with every frame kept for the reports.
    -O1)
  set(umbra_fuzz_link_flags ${UMBRA_SANITIZE_FLAGS})
elseif(NOT UMBRA_SANITIZER STREQUAL "")
  message(FATAL_ERROR
          "UMBRA_FUZZ builds with UMBRA_SANITIZER address (the fuzz preset) "
          "or empty, with the flags in CMAKE_CXX_FLAGS (ClusterFuzzLite)")
endif()

# Applies the settings of the fuzz build to `target`.
function(umbra_apply_fuzz_settings target)
  target_include_directories(${target} PRIVATE
    "${PROJECT_SOURCE_DIR}/include")
  target_include_directories(${target} SYSTEM PRIVATE
    "${UMBRA_MDNS_INCLUDE_DIR}")
  target_link_libraries(${target} PRIVATE Imath::Imath)
  target_compile_definitions(${target} PRIVATE
    _LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG)
  if(UMBRA_SANITIZER)
    umbra_apply_compiler_settings(${target})
    umbra_apply_warnings(${target})
    umbra_apply_safety(${target})
    target_compile_options(${target} PRIVATE ${umbra_fuzz_compile_flags})
    target_link_options(${target} PRIVATE ${umbra_fuzz_link_flags})
  endif()
endfunction()

# The parts of base the parsers use: errors, a build's text and the log.
add_library(umbra_fuzz_core STATIC
  "${PROJECT_SOURCE_DIR}/src/base/core/build.cc"
  "${PROJECT_SOURCE_DIR}/src/base/core/error.cc"
  "${PROJECT_SOURCE_DIR}/src/base/diagnostic/log.cc")
umbra_apply_fuzz_settings(umbra_fuzz_core)

# OpenUSD's IES parser, with the one source of its Gf library that the parser
# calls, and pxr.h, which OpenUSD's configure writes: built as the module ies
# builds it, with exceptions and RTTI and without umbra's warnings.
include("${UMBRA_OPENUSD_SOURCE_DIR}/cmake/defaults/Version.cmake")
set(PXR_USE_NAMESPACES 1)
set(PXR_EXTERNAL_NAMESPACE pxr)
# As OpenUSD names it, so that the pxr.h the prefix may install agrees.
set(PXR_INTERNAL_NAMESPACE
    "pxrInternal_v${PXR_MAJOR_VERSION}_${PXR_MINOR_VERSION}_${PXR_PATCH_VERSION}")
set(PXR_PYTHON_SUPPORT_ENABLED 0)
set(PXR_PREFER_SAFETY_OVER_SPEED 1)
set(PXR_ARCH_PREFER_TSC_TIMING 0)
set(PXR_ARCH_SUPPORT_MALLOC_HOOKS 0)
set(umbra_fuzz_pxr_headers "${CMAKE_CURRENT_BINARY_DIR}/pxr-headers")
configure_file("${UMBRA_OPENUSD_SOURCE_DIR}/pxr/pxr.h.in"
               "${umbra_fuzz_pxr_headers}/pxr/pxr.h" @ONLY)
set(umbra_fuzz_pxr_ies_dir
    "${UMBRA_OPENUSD_SOURCE_DIR}/pxr/imaging/plugin/hdEmbree/pxrIES")
add_library(umbra_fuzz_pxr_ies STATIC
  "${umbra_fuzz_pxr_ies_dir}/ies.cpp"
  "${umbra_fuzz_pxr_ies_dir}/pxrIES.cpp"
  "${UMBRA_OPENUSD_SOURCE_DIR}/pxr/base/gf/math.cpp")
target_include_directories(umbra_fuzz_pxr_ies SYSTEM BEFORE PUBLIC
  "${umbra_fuzz_pxr_headers}" "${UMBRA_OPENUSD_SOURCE_DIR}")
umbra_apply_fuzz_settings(umbra_fuzz_pxr_ies)
target_compile_options(umbra_fuzz_pxr_ies PRIVATE
  -fexceptions -frtti -w "SHELL:-include cstdlib")

# The sources of each parser.
set(umbra_fuzz_mdns_sources
  "${PROJECT_SOURCE_DIR}/src/base/bridge/mdns/records.cc")
set(umbra_fuzz_cluster_sources
  "${PROJECT_SOURCE_DIR}/src/network/transport/connection.cc"
  "${PROJECT_SOURCE_DIR}/src/network/transport/frame.cc"
  "${PROJECT_SOURCE_DIR}/src/network/transport/handshake.cc"
  "${PROJECT_SOURCE_DIR}/src/network/transport/message.cc"
  "${PROJECT_SOURCE_DIR}/src/network/transport/transport.cc")
# The decoders of a run's messages, with the pass ranges and the zone passes
# they read; they send through the connection of src/network/transport.
set(umbra_fuzz_remote_sources
  "${PROJECT_SOURCE_DIR}/src/contract/film/pass_ranges.cc"
  "${PROJECT_SOURCE_DIR}/src/contract/film/zone_passes.cc"
  "${PROJECT_SOURCE_DIR}/src/contract/product/image_tiles.cc"
  "${PROJECT_SOURCE_DIR}/src/contract/pass/learning.cc"
  "${PROJECT_SOURCE_DIR}/src/network/protocol/figures_wire.cc"
  "${PROJECT_SOURCE_DIR}/src/network/protocol/film_sender.cc"
  "${PROJECT_SOURCE_DIR}/src/network/protocol/learning_messages.cc"
  "${PROJECT_SOURCE_DIR}/src/network/protocol/protocol.cc")
set(umbra_fuzz_ies_profile_sources
  "${PROJECT_SOURCE_DIR}/src/render/frontend/ies/ies_photometry.cc")
set(umbra_fuzz_ies_tilt_sources
  "${PROJECT_SOURCE_DIR}/src/render/frontend/ies/ies_tilt.cc")
# The checkpoint's read and its write, over the file in memory.
set(umbra_fuzz_checkpoint_sources
  memory_exr.cc
  "${PROJECT_SOURCE_DIR}/src/contract/film/pass_ranges.cc"
  "${PROJECT_SOURCE_DIR}/src/contract/film/zone_passes.cc"
  "${PROJECT_SOURCE_DIR}/src/contract/product/image_tiles.cc"
  "${PROJECT_SOURCE_DIR}/src/coordinator/checkpoint/checkpoint_file.cc"
  "${PROJECT_SOURCE_DIR}/src/coordinator/checkpoint/resume.cc")
# The directories of the parsers' private headers.
set(umbra_fuzz_private_dirs
  "${PROJECT_SOURCE_DIR}/src/network/transport")

# Adds the executable <name> from SOURCES, linked with LINK.
function(umbra_add_fuzz_executable name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LINK")
  add_executable(${name} ${arg_SOURCES})
  target_include_directories(${name} PRIVATE ${umbra_fuzz_private_dirs})
  target_link_libraries(${name} PRIVATE umbra_fuzz_core)
  target_link_options(${name} PRIVATE ${arg_LINK})
  umbra_apply_fuzz_settings(${name})
endfunction()

umbra_add_fuzz_executable(mdns_records_fuzzer
  SOURCES mdns_records_fuzzer.cc ${umbra_fuzz_mdns_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
umbra_add_fuzz_executable(cluster_connection_fuzzer
  SOURCES cluster_connection_fuzzer.cc ${umbra_fuzz_cluster_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
umbra_add_fuzz_executable(remote_protocol_fuzzer
  SOURCES remote_protocol_fuzzer.cc ${umbra_fuzz_remote_sources}
    ${umbra_fuzz_cluster_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
target_link_libraries(remote_protocol_fuzzer PRIVATE OpenQMC::OpenQMC)
umbra_add_fuzz_executable(ies_profile_fuzzer
  SOURCES ies_profile_fuzzer.cc ${umbra_fuzz_ies_profile_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
target_link_libraries(ies_profile_fuzzer PRIVATE umbra_fuzz_pxr_ies)
# What pxrIES throws, the parser catches: it is built as the module ies is.
target_compile_options(ies_profile_fuzzer PRIVATE -fexceptions -frtti)
umbra_add_fuzz_executable(ies_tilt_fuzzer
  SOURCES ies_tilt_fuzzer.cc ${umbra_fuzz_ies_tilt_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
umbra_add_fuzz_executable(checkpoint_fuzzer
  SOURCES checkpoint_fuzzer.cc ${umbra_fuzz_checkpoint_sources}
  LINK ${UMBRA_FUZZ_ENGINE})
target_link_libraries(checkpoint_fuzzer PRIVATE OpenQMC::OpenQMC)

# The seed corpora, written into corpus/ by the encoders whose messages and
# checkpoints the parsers read.
umbra_add_fuzz_executable(umbra_fuzz_seeds
  SOURCES seeds.cc ${umbra_fuzz_mdns_sources} ${umbra_fuzz_cluster_sources}
    ${umbra_fuzz_remote_sources} ${umbra_fuzz_checkpoint_sources})
target_link_libraries(umbra_fuzz_seeds PRIVATE OpenQMC::OpenQMC)
set_target_properties(umbra_fuzz_seeds PROPERTIES EXCLUDE_FROM_ALL ON)
add_custom_target(fuzz-seeds
  COMMAND umbra_fuzz_seeds "${CMAKE_CURRENT_SOURCE_DIR}/corpus"
  COMMENT "Writing the seed corpora of the fuzz targets"
  VERBATIM)
