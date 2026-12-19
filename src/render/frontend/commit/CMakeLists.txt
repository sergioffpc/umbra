# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(pxr CONFIG REQUIRED)

# The commit reads the delegate's prims, whose headers include Hydra's: it
# is built with exceptions and RTTI, as the delegate is.
umbra_add_module(
  render/frontend/commit
  EXCEPTIONS
  SOURCES
  commit.cc
  commit_cameras.cc
  commit_description.cc
  commit_geometry.cc
  commit_lights.cc
  commit_materials.cc
  commit_products.cc
  commit_textures.cc
  commit_warnings.cc
  views.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  contract::prim
  contract::product
  device::validation
  render::backend::camera
  render::frontend::delegate
  render::frontend::scene
  LINK
  tf
  sdf)
