# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Source-based code coverage of every umbra source file (the coverage preset,
# `python3 -m forge coverage`). It informs and never gates: there is no
# minimum to meet. CI's coverage job runs it on every push to develop and on
# manual dispatch, writes the coverage per module to the job's summary and
# keeps the HTML report as an artifact; it runs on no pull request and no
# ruleset requires it.
#
# With UMBRA_COVERAGE on, every umbra target is instrumented
# (-fprofile-instr-generate -fcoverage-mapping). The coverage test preset
# sets LLVM_PROFILE_FILE so that each test process writes a raw profile to
# <build>/profiles/, and the coverage-report target merges them with
# llvm-profdata and writes the llvm-cov reports to <build>/report/. See
# GenerateCoverageReport.cmake.
#
# llvm-cov reports only the code of the objects it is given, so it is given
# every test executable and every module library: a file no test reaches is
# listed at 0% instead of missing. The umbra executable is not one: it only
# glues the modules together, and no test runs it. The bridges
# (src/base/bridge) wrap the dependencies and stay out of the totals. The GPU
# module needs a GPU to run, which CI does not have, so it is reported apart,
# from its own objects.
#
# The settings apply through umbra_apply_coverage(<target>), called by the
# helpers in UmbraModules.cmake, which also call
# umbra_map_coverage_headers(<target> <scope> <include root>) for each module
# whose headers a target sees, and umbra_add_coverage_object(<target> [GPU])
# for each test and module; umbra_add_coverage_object(<target> GPU) adds a
# target to the GPU module's report.

include_guard(GLOBAL)

option(UMBRA_COVERAGE "Instrument the build for source-based code coverage" OFF)

if(UMBRA_COVERAGE)
  # The profile tools that sit next to the compiler, as the LLVM binary tools
  # in UmbraCompiler.cmake.
  foreach(umbra_tool IN ITEMS profdata cov)
    string(TOUPPER "${umbra_tool}" umbra_tool_var)
    find_program(UMBRA_LLVM_${umbra_tool_var} NAMES llvm-${umbra_tool}
                 HINTS "${umbra_compiler_dir}" "${umbra_compiler_real_dir}"
                 REQUIRED)
  endforeach()
endif()

function(umbra_apply_coverage target)
  if(NOT UMBRA_COVERAGE)
    return()
  endif()
  target_compile_options(${target} PRIVATE
    -fprofile-instr-generate -fcoverage-mapping)
  target_link_options(${target} PRIVATE -fprofile-instr-generate)
endfunction()

# A module's public headers are included through a link under the build tree
# (UmbraModules.cmake), and the coverage mapping records the path a header
# was found by. The map names them by their path in include/umbra/ instead,
# so that they are reported with the module's sources and not taken for
# generated files.
function(umbra_map_coverage_headers target scope include_root)
  if(UMBRA_COVERAGE)
    target_compile_options(${target} ${scope}
      "-fcoverage-prefix-map=${include_root}/umbra=${PROJECT_SOURCE_DIR}/include/umbra")
  endif()
endfunction()

function(umbra_add_coverage_object target)
  if(NOT UMBRA_COVERAGE)
    return()
  endif()
  if(ARGN STREQUAL "GPU")
    set_property(GLOBAL APPEND PROPERTY UMBRA_COVERAGE_GPU_OBJECTS ${target})
  else()
    set_property(GLOBAL APPEND PROPERTY UMBRA_COVERAGE_OBJECTS ${target})
  endif()
endfunction()

# Returns the files of targets, "|"-separated, so that the list stays one
# argument of the command.
function(umbra_coverage_files out)
  set(files "")
  foreach(target IN LISTS ARGN)
    list(APPEND files "$<TARGET_FILE:${target}>")
  endforeach()
  list(JOIN files "|" files)
  set(${out} "${files}" PARENT_SCOPE)
endfunction()

# Defines the coverage-report target once every target is known.
function(umbra_define_coverage_report)
  get_property(targets GLOBAL PROPERTY UMBRA_COVERAGE_OBJECTS)
  get_property(gpu_targets GLOBAL PROPERTY UMBRA_COVERAGE_GPU_OBJECTS)
  umbra_coverage_files(objects ${targets})
  umbra_coverage_files(gpu_objects ${gpu_targets})
  add_custom_target(coverage-report
    COMMAND "${CMAKE_COMMAND}"
            "-DPROFDATA=${UMBRA_LLVM_PROFDATA}"
            "-DCOV=${UMBRA_LLVM_COV}"
            "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
            "-DPROFILE_DIR=${PROJECT_BINARY_DIR}/profiles"
            "-DREPORT_DIR=${PROJECT_BINARY_DIR}/report"
            "-DOBJECTS=${objects}"
            "-DGPU_OBJECTS=${gpu_objects}"
            -P "${PROJECT_SOURCE_DIR}/cmake/GenerateCoverageReport.cmake"
    DEPENDS ${targets} ${gpu_targets}
    COMMENT "Generating the coverage report"
    VERBATIM)
endfunction()

if(UMBRA_COVERAGE)
  cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}"
                 CALL umbra_define_coverage_report)
endif()
