# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The sinks that the tests of every module capture the log and the progress
# with, since base/diagnostic writes nothing without one
# (umbra_add_test_support).

umbra_add_test_support(
  base/diagnostic
  SOURCES
  diagnostics_capture.cc
  DEPENDS
  base::core
  base::diagnostic
  base::quantity)

umbra_add_test(
  umbra_base_diagnostic_tests
  SOURCES
  log_test.cc
  number_format_test.cc
  progress_test.cc
  word_list_test.cc
  DEPENDS
  base::core
  base::diagnostic
  base::quantity)
target_link_libraries(umbra_base_diagnostic_tests PRIVATE
                      umbra_base_diagnostic_test_support)
