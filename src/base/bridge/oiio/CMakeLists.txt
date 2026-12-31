# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(OpenImageIO 3 CONFIG REQUIRED)

umbra_add_bridge(
  oiio
  SOURCES
  add_layer.cc
  exr_access.cc
  oiio.cc
  whole_file.cc
  DEPENDS
  base::core
  base::diagnostic
  base::quantity
  LINK
  OpenImageIO::OpenImageIO)
