# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# What a render does with a frame once its passes are rendered, with no
# OpenUSD and no Hydra: the render delegate and the coordinator node share it.
umbra_add_module(
  render
  SOURCES
  buffer_layout.cc
  channels.cc
  denoiser.cc
  display.cc
  film_color.cc
  frame_rate.cc
  hints.cc
  outputs.cc
  peak_rss.cc
  product_file.cc
  render_vars.cc
  report_json.cc
  settings_products.cc
  stage_identity.cc
  DEPENDS
  core
  device
  ext::json
  ext::ocio
  ext::oidn
  ext::oiio
  math)
