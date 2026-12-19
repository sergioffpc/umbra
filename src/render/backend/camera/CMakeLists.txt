# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  render/backend/camera
  SOURCES
  camera_rays.cc
  DEPENDS
  base::core
  base::math
  base::quantity
  contract::prim
  contract::product)
