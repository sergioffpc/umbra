# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(pxr CONFIG REQUIRED)

# The session drives OpenUSD and Hydra: it is built with exceptions and
# RTTI, as the delegate is.
umbra_add_module(
  render/frontend/session
  EXCEPTIONS
  SOURCES
  device_lines.cc
  frame_estimate.cc
  frames_in_progress.cc
  learning_render.cc
  memory_hints.cc
  render_plan.cc
  render_task.cc
  session.cc
  sync_lines.cc
  DEPENDS
  base::bridge::openpgl
  base::bridge::usd
  base::core
  base::diagnostic
  base::machine
  base::quantity
  contract::metric
  contract::pass
  contract::prim
  contract::product
  contract::stage_identity
  device::pipeline
  render::backend::guiding
  render::frontend::commit
  render::frontend::delegate
  render::frontend::ies
  render::frontend::scene
  render::frontend::subdivision
  LINK
  tf
  gf
  sdf
  usd
  usdGeom
  usdRender
  hd
  hdsi
  usdImaging)
