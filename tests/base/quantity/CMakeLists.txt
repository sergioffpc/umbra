# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# FUZZTEST: the wrapping multiply is checked as a property test.

umbra_add_test(
  umbra_base_quantity_tests
  FUZZTEST
  SOURCES
  apportion_test.cc
  byte_rate_test.cc
  fraction_test.cc
  identity_test.cc
  index_test.cc
  network_test.cc
  numbered_test.cc
  quantity_format_test.cc
  quantity_test.cc
  rational_test.cc
  shutter_time_test.cc
  time_code_test.cc
  wrapping_test.cc
  DEPENDS
  base::quantity)
