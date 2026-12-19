# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The coordinator node of a distributed render, which holds no scene and creates
# no device: it reads the render settings through ext::usd's Scene, which
# keeps OpenUSD's headers inside the bridge, so it is built without
# exceptions and RTTI, and links no Hydra library.
umbra_add_module(
  coordinator
  SOURCES
  cancel_confirmation.cc
  checkpoints.cc
  cluster_map.cc
  coordinator_node.cc
  film_display.cc
  film_interval.cc
  frame_measures.cc
  frame_passes.cc
  frame_report.cc
  frame_run.cc
  frame_write.cc
  members.cc
  pass_ledger.cc
  product_film.cc
  product_frame_state.cc
  product_progress.cc
  products.cc
  run.cc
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
