# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The tests see the delegate's public headers, for gf.h, without linking
# the delegate.

umbra_add_test(
  umbra_render_frontend_ies_tests
  SOURCES
  ies_photometry_test.cc
  ies_tilt_test.cc
  DEPENDS
  base::math
  base::quantity
  render::frontend::ies)
umbra_see_headers(umbra_render_frontend_ies_tests PRIVATE
                  render/frontend/delegate)
