# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_coordinator_checkpoint_tests
  SOURCES
  checkpoint_file_test.cc
  resume_test.cc
  DEPENDS
  base::bridge::oiio
  base::core
  base::quantity
  contract::film
  contract::metric
  contract::product
  coordinator::checkpoint
  device::pipeline)
