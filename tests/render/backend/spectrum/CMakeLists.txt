# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The seeded uniforms come from the integrator's test support.

umbra_add_test(
  umbra_render_backend_spectrum_tests
  SOURCES
  blackbody_test.cc
  observer_test.cc
  sampled_spectrum_test.cc
  uplift_test.cc
  wavelengths_test.cc
  DEPENDS
  base::colorimetry
  base::math
  base::quantity
  render::backend::density
  render::backend::spectrum)
target_link_libraries(umbra_render_backend_spectrum_tests PRIVATE
                      umbra_render_backend_integrator_test_support)
