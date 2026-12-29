# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/pass
  SOURCES
  image_tile_counter.cc
  learning.cc
  other_devices.cc
  pass_ledger.cc
  product_passes.cc
  takers.cc
  zone_feed.cc
  zone_size.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::math
  base::quantity
  contract::film
  contract::product)
