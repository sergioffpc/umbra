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
  denoiser.cc
  frame_summary.cc
  hints.cc
  outputs.cc
  DEPENDS
  core
  device
  ext::oidn
  LINK
  Imath::Imath)
