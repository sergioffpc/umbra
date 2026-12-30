# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  coordinator/image
  SOURCES
  channels.cc
  denoiser.cc
  display.cc
  film_color.cc
  frame_rate.cc
  lit_pixels.cc
  product_file.cc
  DEPENDS
  base::bridge::oidn
  base::bridge::oiio
  base::colorimetry
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::math
  base::quantity
  contract::product)
