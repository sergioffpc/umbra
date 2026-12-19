# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_base_colorimetry_tests
  SOURCES
  colorimetry_test.cc
  DEPENDS
  base::colorimetry)
