# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_spectrum_tests
  SOURCES
  blackbody_test.cc
  observer_test.cc
  sampled_spectrum_test.cc
  uplift_test.cc
  wavelengths_test.cc
  DEPENDS
  core
  device
  math
  sampling
  spectrum)
# The seeded uniforms of the integrator's test support.
target_link_libraries(umbra_spectrum_tests PRIVATE
                                           umbra_integrator_test_support)
