# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The test builds the one source it tests, which holds no OpenUSD type,
# and sees the delegate's public headers without linking the delegate and
# OpenUSD with it.

umbra_add_test(
  umbra_render_frontend_delegate_tests
  SOURCES
  motion_samples_test.cc
  "${PROJECT_SOURCE_DIR}/src/render/frontend/delegate/motion_samples.cc"
  DEPENDS
  base::math
  render::frontend::scene)
umbra_see_headers(umbra_render_frontend_delegate_tests PRIVATE
                  render/frontend/delegate)
