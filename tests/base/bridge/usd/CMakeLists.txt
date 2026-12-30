# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The OpenUSD bridge's tests, on stages built in memory and on the files of
# data/. They link OpenUSD's Sdf, Usd, UsdGeom and Work, whose headers need
# RTTI, and so are built as the bridge is. The clip layers' tests also build
# the stage's identity on them, through contract/stage_digest.

find_package(pxr CONFIG REQUIRED)

umbra_add_test(
  umbra_base_bridge_usd_tests
  SOURCES
  clip_layers_test.cc
  render_settings_test.cc
  stage_test.cc
  DEPENDS
  base::bridge::usd
  base::core
  contract::stage_digest
  contract::stage_identity)
target_link_libraries(umbra_base_bridge_usd_tests PRIVATE sdf usd usdGeom work)
# The directory of the files the tests open.
target_compile_definitions(
  umbra_base_bridge_usd_tests
  PRIVATE UMBRA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
umbra_enable_exceptions(umbra_base_bridge_usd_tests)
