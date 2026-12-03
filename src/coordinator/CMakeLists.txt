# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The coordinator of a distributed render, which holds no scene and creates
# no device: it reads the render settings through ext::usd, which reaches
# OpenUSD's headers, so it is built as a bridge is, with exceptions and RTTI,
# and links no Hydra library.
umbra_add_module(
  coordinator
  EXCEPTIONS
  SOURCES
  checkpoints.cc
  cluster_map.cc
  coordinator.cc
  film_display.cc
  film_fold.cc
  frame_report.cc
  members.cc
  pass_ledger.cc
  product_progress.cc
  products.cc
  DEPENDS
  core
  cluster
  device
  ext::json
  ext::oiio
  remote
  render
  resume
  ext::usd)
