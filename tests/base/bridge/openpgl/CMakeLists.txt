# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The Open PGL bridge's tests: fields trained from made-up samples, and read
# back from their bytes. The tests read the bytes through Open PGL's own
# header of their layout, openpgl/surfacefieldexport.h.

find_package(openpgl 0.7.1 CONFIG REQUIRED)

umbra_add_test(
  umbra_base_bridge_openpgl_tests
  SOURCES
  distribution_test.cc
  field_test.cc
  DEPENDS
  base::bridge::openpgl
  base::core
  base::math
  base::quantity)
target_link_libraries(umbra_base_bridge_openpgl_tests PRIVATE openpgl::openpgl)

# The test that includes oneTBB keeps the default visibility in Release (see
# umbra_keep_default_visibility in cmake/UmbraModules.cmake).
umbra_keep_default_visibility(umbra_base_bridge_openpgl_tests field_test.cc)
