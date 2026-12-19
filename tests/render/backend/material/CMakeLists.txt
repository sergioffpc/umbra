# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The reciprocity test comes from the integrator's test support.

umbra_add_test(
  umbra_render_backend_material_tests
  SOURCES
  base_color_test.cc
  lambert_test.cc
  DEPENDS
  base::math
  contract::prim
  render::backend::density
  render::backend::material
  render::backend::spectrum)
target_link_libraries(umbra_render_backend_material_tests PRIVATE
                      umbra_render_backend_integrator_test_support)
