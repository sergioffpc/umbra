# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests of `umbra denoise`. They write frames' files into the scratch
# directories of the checkpoint's tests,
# tests/coordinator/checkpoint/scratch_directory.h.

umbra_add_test(
  umbra_denoise_tests
  SOURCES
  denoise_plan_test.cc
  denoise_stats_test.cc
  denoise_test.cc
  DEPENDS
  base::bridge::json
  base::bridge::oiio
  base::core
  base::diagnostic
  base::quantity
  contract::metric
  contract::product
  coordinator::directory
  coordinator::image
  denoise)
target_link_libraries(umbra_denoise_tests PRIVATE
                      umbra_base_diagnostic_test_support)
