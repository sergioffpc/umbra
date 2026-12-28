# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/film
  SOURCES
  film_carry.cc
  film_layout.cc
  host_film.cc
  pass_ranges.cc
  product_film.cc
  zone_passes.cc
  DEPENDS
  base::core
  base::identity
  base::math
  base::quantity
  contract::product)
