# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

find_package(openpgl 0.7.1 CONFIG REQUIRED)

umbra_add_bridge(
  openpgl
  SOURCES
  distribution.cc
  field.cc
  openpgl.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  LINK
  openpgl::openpgl)
