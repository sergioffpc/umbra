# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/pipeline
  SOURCES
  device.cc
  device_threads.cc
  frame_render.cc
  frame_schedule.cc
  DEPENDS
  base::core
  base::diagnostic
  base::machine
  base::quantity
  base::thread
  contract::film
  contract::metric
  contract::pass
  contract::prim
  contract::product
  render::backend::guiding)
