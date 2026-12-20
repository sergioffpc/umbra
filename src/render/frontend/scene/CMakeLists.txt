# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# The host copies: the scene as the sync reads it, before a commit.
umbra_add_module(
  render/frontend/scene
  SOURCES
  host_copy.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  contract::metric
  contract::prim
  contract::product
  render::frontend::ies)
