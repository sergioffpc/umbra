# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# FUZZTEST: checked as property tests too, over the domains of
# tests/base/math/property_domains.h and camera_domains.cc. The chi-square
# test of the integrator's test support checks the lens's sampling.

umbra_add_test(
  umbra_render_backend_camera_tests
  FUZZTEST
  SOURCES
  camera_rays_test.cc
  camera_domains.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  contract::prim
  contract::product
  device::pipeline
  render::backend::camera
  render::backend::pixel)
target_link_libraries(umbra_render_backend_camera_tests PRIVATE
                      umbra_base_math_test_support
                      umbra_render_backend_integrator_test_support)
