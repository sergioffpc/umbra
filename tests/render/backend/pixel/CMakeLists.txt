# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# FUZZTEST: checked as property tests too, over the domains of
# tests/base/math/property_domains.h. The chi-square test of the integrator's
# test support checks the filter's sampling.

umbra_add_test(
  umbra_render_backend_pixel_tests
  FUZZTEST
  SOURCES
  accumulation_test.cc
  pixel_filter_test.cc
  DEPENDS
  base::math
  base::quantity
  contract::film
  contract::product
  render::backend::pixel)
target_link_libraries(umbra_render_backend_pixel_tests PRIVATE
                      umbra_base_math_test_support
                      umbra_render_backend_integrator_test_support)
