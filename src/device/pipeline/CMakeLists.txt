# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/pipeline
  SOURCES
  device.cc
  device_choice.cc
  device_threads.cc
  frame_render.cc
  frame_schedule.cc
  memory_check.cc
  memory_estimate.cc
  memory_tree.cc
  DEPENDS
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity
  base::thread
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  render::backend::guiding)
