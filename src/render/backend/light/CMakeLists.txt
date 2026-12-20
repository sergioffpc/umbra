# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The shapes of the lights, how points are drawn on them, and what they emit.
# All of it is header-only, except the table of emitters that host code makes.
umbra_add_module(
  render/backend/light
  SOURCES
  emitter.cc
  DEPENDS
  base::colorimetry
  base::core
  base::math
  base::quantity
  contract::prim
  render::backend::density
  render::backend::spectrum)
