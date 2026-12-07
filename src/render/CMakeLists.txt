# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

# What a render does with a frame once its passes are rendered, with no
# OpenUSD and no Hydra: the render delegate and the coordinator share it.
umbra_add_module(
  render
  SOURCES
  buffer_layout.cc
  channels.cc
  denoiser.cc
  display.cc
  frame_rate.cc
  frame_summary.cc
  hints.cc
  outputs.cc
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
  LINK
  Imath::Imath)
