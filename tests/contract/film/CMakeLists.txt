# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_film_tests
  SOURCES
  film_carry_test.cc
  film_layout_test.cc
  host_film_test.cc
  product_film_test.cc
  zone_passes_test.cc
  zone_pixels_test.cc
  DEPENDS
  base::core
  base::identity
  base::quantity
  contract::film
  contract::product)
