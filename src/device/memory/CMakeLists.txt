# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/memory
  SOURCES
  accel_update.cc
  held_prims.cc
  DEPENDS
  base::core
  base::quantity
  contract::prim
  contract::product
  render::backend::camera)
