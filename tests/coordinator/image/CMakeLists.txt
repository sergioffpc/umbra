# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_coordinator_image_tests
  SOURCES
  film_color_test.cc
  lit_pixels_test.cc
  product_file_test.cc
  DEPENDS
  base::colorimetry
  contract::film
  contract::product
  coordinator::image)
