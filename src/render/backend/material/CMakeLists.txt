# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  render/backend/material
  SOURCES
  base_color.cc
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity
  contract::prim
  render::backend::density
  render::backend::spectrum)
