# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(pxr CONFIG REQUIRED)

umbra_add_bridge(
  usd
  SOURCES
  render_settings.cc
  scene.cc
  stage.cc
  usd.cc
  DEPENDS
  base::core
  base::diagnostic
  base::quantity
  LINK
  tf
  work
  plug
  sdf
  usd
  usdRender)
