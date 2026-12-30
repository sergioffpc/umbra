# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(pxr CONFIG REQUIRED)

# The Hydra render delegate. It derives from Hydra's classes, so it is built
# with exceptions and RTTI, as a bridge is.
umbra_add_module(
  render/frontend/delegate
  EXCEPTIONS
  SOURCES
  asset.cc
  camera_prim.cc
  color_space.cc
  hydra.cc
  ies_profile.cc
  instancer.cc
  light.cc
  material.cc
  material_prim.cc
  mesh.cc
  mesh_prim.cc
  motion.cc
  motion_samples.cc
  own_materials.cc
  primvar.cc
  render_pass.cc
  render_settings_prim.cc
  scene_index.cc
  subdivided_mesh.cc
  sync_counter.cc
  unsupported_prim.cc
  DEPENDS
  base::bridge::ocio
  base::core
  base::diagnostic
  base::math
  base::quantity
  device::pipeline
  render::frontend::ies
  render::frontend::scene
  render::frontend::subdivision
  shared::film
  shared::metric
  shared::pass
  shared::prim
  shared::product
  LINK
  tf
  gf
  vt
  work
  plug
  ar
  sdf
  usd
  usdGeom
  usdShade
  usdRender
  hd
  hio
  pxOsd
  hdsi
  usdImaging)
