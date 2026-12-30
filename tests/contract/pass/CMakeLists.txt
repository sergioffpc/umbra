# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_pass_tests
  SOURCES
  image_tile_counter_test.cc
  learning_test.cc
  pass_feed_test.cc
  pass_ledger_test.cc
  product_passes_test.cc
  share_by_rate_test.cc
  takers_test.cc
  zone_feed_test.cc
  zone_size_test.cc
  DEPENDS
  base::core
  base::identity
  base::math
  base::quantity
  contract::film
  contract::pass)
