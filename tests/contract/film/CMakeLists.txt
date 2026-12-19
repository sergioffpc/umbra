# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_film_tests
  SOURCES
  film_layout_test.cc
  product_film_test.cc
  DEPENDS
  base::identity
  base::quantity
  contract::film
  contract::product)
