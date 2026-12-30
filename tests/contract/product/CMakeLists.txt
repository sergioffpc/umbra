# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_product_tests
  SOURCES
  buffer_layout_test.cc
  crop_test.cc
  image_test.cc
  image_tiles_test.cc
  outputs_test.cc
  render_vars_test.cc
  settings_products_test.cc
  DEPENDS
  base::core
  base::quantity
  contract::product)
