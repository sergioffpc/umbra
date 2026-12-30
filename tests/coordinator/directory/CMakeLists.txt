# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The scratch directory of the checkpoint's tests,
# tests/coordinator/checkpoint/scratch_directory.h, holds the run directories.

umbra_add_test(
  umbra_coordinator_directory_tests
  SOURCES
  frames_test.cc
  product_frames_test.cc
  run_directory_test.cc
  DEPENDS
  base::core
  base::quantity
  contract::metric
  contract::product
  coordinator::checkpoint
  coordinator::directory)
