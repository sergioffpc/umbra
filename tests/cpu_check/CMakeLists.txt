# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The CPU check of apps/umbra, built into its test as into umbra, with the
# same flags (apps/umbra/CMakeLists.txt): the baseline of the target and
# UMBRA_ARCH. Its .preinit_array entry checks the test's own CPU too.

set(umbra_cpu_check "${PROJECT_SOURCE_DIR}/apps/umbra/cpu_check.cc")
umbra_add_test(umbra_cpu_check_tests SOURCES cpu_check_test.cc
               "${umbra_cpu_check}" DEPENDS base::core)
set_source_files_properties("${umbra_cpu_check}" PROPERTIES
                            COMPILE_OPTIONS
                              "-march=${UMBRA_ARCH_BASELINE}"
                            COMPILE_DEFINITIONS "UMBRA_ARCH=\"${UMBRA_ARCH}\"")
target_include_directories(umbra_cpu_check_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/apps/umbra")
