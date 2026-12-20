# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The chi-square test comes from the integrator's test support.

umbra_add_test(
  umbra_render_backend_density_tests
  SOURCES
  density_test.cc
  discrete_choice_test.cc
  hero_ratios_test.cc
  mis_weight_test.cc
  sampled_density_test.cc
  spectral_density_test.cc
  DEPENDS
  base::math
  base::quantity
  render::backend::density)
target_link_libraries(umbra_render_backend_density_tests PRIVATE
                      umbra_render_backend_integrator_test_support)
