# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenSubdiv 3.6 CONFIG REQUIRED)

umbra_add_module(
  render/frontend/subdivision
  SOURCES
  dicing.cc
  subdivision.cc
  subdivision_tessellation.cc
  subdivision_topology.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  contract::metric
  contract::prim
  contract::product
  render::frontend::scene
  LINK
  OpenSubdiv::osdCPU)
