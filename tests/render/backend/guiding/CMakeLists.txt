# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The reader's tests compare it with Open PGL's own code, through the Open PGL
# bridge, which trains the fields they read from the samples of the test
# support (umbra_add_test_support), which the benchmarks share. They write fields of their own
# through Open PGL's header of the layout, openpgl/surfacefieldexport.h. The
# chi-square test comes from the integrator's test support.

find_package(openpgl 0.7.1 CONFIG REQUIRED)

# The samples that the tests and the benchmarks train Open PGL's fields on.
umbra_add_test_support(
  render/backend/guiding
  SOURCES
  training_samples.cc
  DEPENDS
  base::bridge::openpgl
  base::math
  base::quantity)

umbra_add_test(
  umbra_render_backend_guiding_tests
  SOURCES
  field_arrays_test.cc
  guiding_field_test.cc
  streamed_region_test.cc
  DEPENDS
  base::bridge::openpgl
  base::core
  base::math
  base::quantity
  render::backend::density
  render::backend::guiding)
# The reader's copy of Open PGL's layout lies among its sources
# (src/render/backend/guiding/exported_layout.h): the tests check it against
# Open PGL's header.
target_include_directories(umbra_render_backend_guiding_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/src/render/backend/guiding")
target_link_libraries(umbra_render_backend_guiding_tests PRIVATE
                      openpgl::openpgl
                      umbra_render_backend_guiding_test_support
                      umbra_render_backend_integrator_test_support)
