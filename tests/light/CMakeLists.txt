# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_light_tests
  SOURCES
  emitter_test.cc
  infinite_lights_test.cc
  light_sampling_test.cc
  light_shapes_test.cc
  shape_sampling_test.cc
  DEPENDS
  core
  device
  light
  math
  sampling
  spectrum)
# The chi-square test comes from the integrator's test support.
target_link_libraries(umbra_light_tests PRIVATE umbra_integrator_test_support)
