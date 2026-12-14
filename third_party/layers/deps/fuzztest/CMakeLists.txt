# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The build of FuzzTest, the property-testing framework of umbra's tests,
# which layers/deps.cmake configures as the project of its fuzztest step:
#
#   cmake -S <this directory> -B <build> -DFUZZTEST_SOURCE_DIR=<fuzztest> ...
#
# FuzzTest's own CMake build is meant to be added to the project that uses
# it, and installs nothing. This project adds it, builds the libraries of its
# unit-test mode, fuzztest::fuzztest and fuzztest::init_fuzztest, and installs
# them with their headers and a CMake package, fuzztest, that umbra's tests
# find. Its fuzzing mode, its grammar domains and its tools are not built.
#
# FuzzTest's build fetches its dependencies with FetchContent when it
# configures. The first declaration of a name is the one FetchContent keeps,
# so the declarations below, made before FuzzTest's, decide where each comes
# from, and none is downloaded:
#
#   abseil-cpp, googletest, re2  the packages the layer installed before this
#                                project, found with find_package: FuzzTest
#                                and umbra's tests share one copy of each;
#   antlr_cpp                    an empty directory: only FuzzTest's grammar
#                                code generator compiles the ANTLR runtime,
#                                and it is not built.
#
# FETCHCONTENT_FULLY_DISCONNECTED makes any other fetch an error rather than
# a download.

cmake_minimum_required(VERSION 4.2)

project(umbra_fuzztest LANGUAGES C CXX)

set(FUZZTEST_SOURCE_DIR "" CACHE PATH "The source of FuzzTest")
set(RE2_SOURCE_DIR "" CACHE PATH "The source of the RE2 the layer installed")
foreach(variable IN ITEMS FUZZTEST_SOURCE_DIR RE2_SOURCE_DIR)
  if(NOT IS_DIRECTORY "${${variable}}")
    message(FATAL_ERROR "${variable} '${${variable}}' is not a directory")
  endif()
endforeach()

include(FetchContent)
include(GNUInstallDirs)

set(FETCHCONTENT_FULLY_DISCONNECTED ON)
set(umbra_no_source "${CMAKE_CURRENT_BINARY_DIR}/no-source")
file(MAKE_DIRECTORY "${umbra_no_source}")
FetchContent_Declare(abseil-cpp SOURCE_DIR "${umbra_no_source}"
                     FIND_PACKAGE_ARGS NAMES absl CONFIG REQUIRED)
FetchContent_Declare(googletest SOURCE_DIR "${umbra_no_source}"
                     FIND_PACKAGE_ARGS NAMES GTest CONFIG REQUIRED)
FetchContent_Declare(re2 SOURCE_DIR "${umbra_no_source}"
                     FIND_PACKAGE_ARGS CONFIG REQUIRED)
FetchContent_Declare(antlr_cpp SOURCE_DIR "${umbra_no_source}")

add_subdirectory("${FUZZTEST_SOURCE_DIR}" fuzztest EXCLUDE_FROM_ALL)

# The regular expression domain walks the program RE2 compiles a pattern to,
# through headers that RE2 does not install: it reads them from RE2's source,
# that of the library the layer installed.
target_include_directories(fuzztest_regexp_dfa PRIVATE "${RE2_SOURCE_DIR}")

# The libraries installed: the two that umbra's tests link and those they
# link, FuzzTest's own, found by following their link libraries.
set(umbra_fuzztest_roots fuzztest_fuzztest fuzztest_init_fuzztest)
set(umbra_fuzztest_targets "")
set(umbra_fuzztest_pending ${umbra_fuzztest_roots})
while(umbra_fuzztest_pending)
  list(POP_FRONT umbra_fuzztest_pending target)
  if(target IN_LIST umbra_fuzztest_targets)
    continue()
  endif()
  list(APPEND umbra_fuzztest_targets ${target})
  get_target_property(type ${target} TYPE)
  set(properties INTERFACE_LINK_LIBRARIES)
  if(NOT type STREQUAL "INTERFACE_LIBRARY")
    list(APPEND properties LINK_LIBRARIES)
  endif()
  foreach(property IN LISTS properties)
    get_target_property(libraries ${target} ${property})
    foreach(library IN LISTS libraries)
      if(TARGET ${library})
        get_target_property(aliased ${library} ALIASED_TARGET)
        if(aliased)
          set(library ${aliased})
        endif()
        if(library MATCHES "^fuzztest_")
          list(APPEND umbra_fuzztest_pending ${library})
        endif()
      endif()
    endforeach()
  endforeach()
endwhile()
list(SORT umbra_fuzztest_targets)

add_custom_target(umbra_fuzztest ALL)
foreach(target IN LISTS umbra_fuzztest_targets)
  get_target_property(type ${target} TYPE)
  if(NOT type STREQUAL "INTERFACE_LIBRARY")
    add_dependencies(umbra_fuzztest ${target})
  endif()
  # The name without its fuzztest_ prefix, as FuzzTest's aliases have it.
  string(REGEX REPLACE "^fuzztest_" "" export_name ${target})
  set_target_properties(${target} PROPERTIES EXPORT_NAME ${export_name})
endforeach()

install(TARGETS ${umbra_fuzztest_targets} EXPORT fuzztest-targets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
# The headers, included from the root of the source as "fuzztest/..." and
# "./common/...".
foreach(directory IN ITEMS fuzztest common)
  install(DIRECTORY "${FUZZTEST_SOURCE_DIR}/${directory}"
          DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
          FILES_MATCHING PATTERN "*.h" PATTERN "*.inc")
endforeach()

set(umbra_package_dir ${CMAKE_INSTALL_LIBDIR}/cmake/fuzztest)
install(EXPORT fuzztest-targets NAMESPACE fuzztest::
        DESTINATION ${umbra_package_dir})
install(FILES fuzztest-config.cmake DESTINATION ${umbra_package_dir})
