# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The tests of the physical properties of light transport, which the tests
# of every rendering module share: the chi-square test of a sampling
# routine, the white furnace, the reciprocity of a BSDF, the agreement of two
# device films and the noise of a color seen at four wavelengths. GoogleTest's assertion results are their answers.
umbra_add_test_support(
  integrator
  SOURCES
  chi_square.cc
  device_agreement.cc
  spectral_noise.cc
  white_furnace.cc
  DEPENDS
  device
  math
  sampling
  spectrum)
find_package(GTest CONFIG REQUIRED)
target_link_libraries(umbra_integrator_test_support PUBLIC GTest::gtest)

umbra_add_test(
  umbra_integrator_tests
  SOURCES
  chi_square_test.cc
  device_agreement_test.cc
  direct_light_test.cc
  indirect_light_test.cc
  path_throughput_test.cc
  pixel_sums_test.cc
  placeholder_test.cc
  reciprocity_test.cc
  white_furnace_test.cc
  DEPENDS
  camera
  device
  film
  integrator
  light
  material
  math
  sampling
  spectrum)
target_link_libraries(umbra_integrator_tests
                      PRIVATE umbra_integrator_test_support)
