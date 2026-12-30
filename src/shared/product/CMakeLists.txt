# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  shared/product
  SOURCES
  buffer_layout.cc
  crop.cc
  image.cc
  image_tiles.cc
  outputs.cc
  render_vars.cc
  settings_products.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  shared::prim)
