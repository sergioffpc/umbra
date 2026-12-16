# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  material
  SOURCES
  base_color.cc
  DEPENDS
  core
  device
  math
  sampling
  spectrum)
