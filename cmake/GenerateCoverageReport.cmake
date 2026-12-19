# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Script run by the coverage-report target (UmbraCoverage.cmake):
#
#   cmake -DPROFDATA=<llvm-profdata> -DCOV=<llvm-cov> -DSOURCE_DIR=<dir>
#         -DPROFILE_DIR=<dir> -DREPORT_DIR=<dir> -DOBJECTS=<file>|<file>...
#         [-DGPU_OBJECTS=<file>|<file>...] -P GenerateCoverageReport.cmake
#
# Merges the raw profiles of PROFILE_DIR into REPORT_DIR/umbra.profdata and
# deletes them, so that the next test run starts afresh. Then writes, to
# REPORT_DIR, the reports of every umbra source file in OBJECTS, those no test
# reaches at 0%: the summary (printed, in summary.txt, and per file in
# summary.json, which `python3 -m forge coverage --summary` reads) and the
# annotated sources (html/index.html). The tests, the generated sources, the
# dependencies and their bridges (src/base/bridge) are left out, and so is the
# GPU module, which needs a GPU: its own summary, from GPU_OBJECTS, is in
# gpu-summary.txt and gpu-summary.json.

cmake_minimum_required(VERSION 4.2)

file(GLOB raw_profiles "${PROFILE_DIR}/*.profraw")
if(NOT raw_profiles)
  message(FATAL_ERROR
          "no raw profiles in ${PROFILE_DIR}: run the tests first "
          "(ctest --preset coverage, or python3 -m forge coverage)")
endif()

file(MAKE_DIRECTORY "${REPORT_DIR}")
set(profile "${REPORT_DIR}/umbra.profdata")
execute_process(
  COMMAND "${PROFDATA}" merge -sparse ${raw_profiles} -o "${profile}"
  COMMAND_ERROR_IS_FATAL ANY)
file(REMOVE ${raw_profiles})

# Returns in <out> the llvm-cov arguments of the "|"-separated objects:
# llvm-cov takes the first as is and the others after -object.
function(object_arguments out objects)
  string(REPLACE "|" ";" objects "${objects}")
  list(POP_FRONT objects first)
  list(TRANSFORM objects PREPEND "-object=")
  set(${out} "${first}" ${objects} PARENT_SCOPE)
endfunction()

# Writes the summary of the objects, restricted by the options, to
# REPORT_DIR/<name>.txt and, per file, to REPORT_DIR/<name>.json, and prints
# it.
function(write_summary name objects)
  execute_process(
    COMMAND "${COV}" report ${objects} ${ARGN}
    OUTPUT_FILE "${REPORT_DIR}/${name}.txt"
    COMMAND_ERROR_IS_FATAL ANY)
  execute_process(
    COMMAND "${COV}" export ${objects} ${ARGN} -summary-only
    OUTPUT_FILE "${REPORT_DIR}/${name}.json"
    COMMAND_ERROR_IS_FATAL ANY)
  file(READ "${REPORT_DIR}/${name}.txt" summary)
  message("${summary}")
endfunction()

string(REGEX REPLACE "([][.*+?^$()|\\])" "\\\\\\1" source_regex
       "${SOURCE_DIR}")
set(gpu_dirs src/device/gpu include/umbra/device/gpu)
list(JOIN gpu_dirs "|" gpu_regex)
# Only the modules' sources: not the tests, the umbra executable, the build
# tree (generated sources), the dependencies or their bridges, nor the GPU
# module.
set(ignored "^${source_regex}/(tests|apps|build|src/base/bridge|include/umbra/base/bridge|${gpu_regex})/|/opt/|/usr/")
set(options "-instr-profile=${profile}" "-ignore-filename-regex=${ignored}")

object_arguments(objects "${OBJECTS}")
write_summary(summary "${objects}" ${options})

file(REMOVE_RECURSE "${REPORT_DIR}/html")
execute_process(
  COMMAND "${COV}" show ${objects} ${options}
          -format=html "-output-dir=${REPORT_DIR}/html"
          -show-line-counts-or-regions -show-branches=count
  COMMAND_ERROR_IS_FATAL ANY)

file(REMOVE "${REPORT_DIR}/gpu-summary.txt" "${REPORT_DIR}/gpu-summary.json")
if(GPU_OBJECTS)
  message("The GPU module, which runs only on a GPU:")
  object_arguments(objects "${GPU_OBJECTS}")
  list(TRANSFORM gpu_dirs PREPEND "${SOURCE_DIR}/")
  write_summary(gpu-summary "${objects}" "-instr-profile=${profile}"
                ${gpu_dirs})
endif()
message("Coverage report: ${REPORT_DIR}/html/index.html")
