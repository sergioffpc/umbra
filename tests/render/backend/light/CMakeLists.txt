# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The chi-square test comes from the integrator's test support.

umbra_add_test(
  umbra_render_backend_light_tests
  SOURCES
  emitter_test.cc
  infinite_lights_test.cc
  light_sampling_test.cc
  light_shapes_test.cc
  shape_sampling_test.cc
  DEPENDS
  base::math
  base::quantity
  contract::prim
  render::backend::density
  render::backend::light
  render::backend::spectrum)
target_link_libraries(umbra_render_backend_light_tests PRIVATE
                      umbra_render_backend_integrator_test_support)
