# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_sampling_tests
  SOURCES
  density_test.cc
  mis_weight_test.cc
  sampled_density_test.cc
  spectral_density_test.cc
  DEPENDS
  core
  math
  sampling)
