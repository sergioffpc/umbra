# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests see the delegate's public headers, for gf.h, without linking
# the delegate.

umbra_add_test(
  umbra_render_frontend_subdivision_tests
  SOURCES
  dicing_test.cc
  subdivision_test.cc
  DEPENDS
  base::math
  base::quantity
  contract::prim
  render::frontend::subdivision)
umbra_see_headers(umbra_render_frontend_subdivision_tests PRIVATE
                  render/frontend/delegate)

# The test that includes oneTBB keeps the default visibility in Release (see
# umbra_keep_default_visibility in cmake/UmbraModules.cmake).
umbra_keep_default_visibility(
  umbra_render_frontend_subdivision_tests
  subdivision_test.cc)
