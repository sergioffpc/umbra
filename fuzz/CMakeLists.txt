# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The libFuzzer targets of the three parsers of bytes from the network,
# built only with UMBRA_FUZZ, which builds nothing else (see the top-level
# CMakeLists.txt):
#
#   mdns_records_fuzzer        the mDNS records decoder of src/ext/mdns;
#   cluster_connection_fuzzer  the framing and the handshake of src/cluster;
#   remote_protocol_fuzzer     the decoders of the messages of a run, of
#                              src/remote/protocol.cc;
#
# and umbra_fuzz_seeds, which writes their seed corpora, corpus/<target>/,
# with the encoders (the fuzz-seeds target runs it).
#
# Each target compiles its parser's sources itself, so that the parsers need
# only Imath, mjansson/mdns and, for the run's messages, whose films include
# the sampler's headers, the header-only OpenQMC, not the dependencies of a
# render. Two builds
# configure it:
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

set(UMBRA_FUZZ_ENGINE "-fsanitize=fuzzer" CACHE STRING
    "Link flags of the fuzzing engine, which provides main()")

if(UMBRA_SANITIZER STREQUAL "address")
  set(umbra_fuzz_compile_flags
    ${UMBRA_SANITIZE_FLAGS} ${UMBRA_SANITIZE_COMPILE_FLAGS}
    -fsanitize=fuzzer-no-link
    # The optimization of ClusterFuzzLite's builds: fast enough to run many
    # inputs a second, with every frame kept for the reports.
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

# The parts of core the parsers use: errors and the log.
add_library(umbra_fuzz_core STATIC
  "${PROJECT_SOURCE_DIR}/src/core/error.cc"
  "${PROJECT_SOURCE_DIR}/src/core/log.cc")
umbra_apply_fuzz_settings(umbra_fuzz_core)

# The sources of each parser.
set(umbra_fuzz_mdns_sources "${PROJECT_SOURCE_DIR}/src/ext/mdns/records.cc")
set(umbra_fuzz_cluster_sources
  "${PROJECT_SOURCE_DIR}/src/cluster/connection.cc"
  "${PROJECT_SOURCE_DIR}/src/cluster/frame.cc"
  "${PROJECT_SOURCE_DIR}/src/cluster/handshake.cc"
  "${PROJECT_SOURCE_DIR}/src/cluster/message.cc"
  "${PROJECT_SOURCE_DIR}/src/cluster/transport.cc")
# The decoders of a run's messages, with the pass ranges they read; they
# send through the connection of src/cluster.
set(umbra_fuzz_remote_sources
  "${PROJECT_SOURCE_DIR}/src/device/pass_ranges.cc"
  "${PROJECT_SOURCE_DIR}/src/remote/figures_wire.cc"
  "${PROJECT_SOURCE_DIR}/src/remote/protocol.cc")
# The directories of the parsers' private headers.
set(umbra_fuzz_private_dirs
  "${PROJECT_SOURCE_DIR}/src/cluster")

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

# The seed corpora, written into corpus/ by the encoders whose messages the
# parsers read.
umbra_add_fuzz_executable(umbra_fuzz_seeds
  SOURCES seeds.cc ${umbra_fuzz_mdns_sources} ${umbra_fuzz_cluster_sources}
    ${umbra_fuzz_remote_sources})
target_link_libraries(umbra_fuzz_seeds PRIVATE OpenQMC::OpenQMC)
set_target_properties(umbra_fuzz_seeds PROPERTIES EXCLUDE_FROM_ALL ON)
add_custom_target(fuzz-seeds
  COMMAND umbra_fuzz_seeds "${CMAKE_CURRENT_SOURCE_DIR}/corpus"
  COMMENT "Writing the seed corpora of the fuzz targets"
  VERBATIM)
