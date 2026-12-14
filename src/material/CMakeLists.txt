# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

umbra_add_module(
  material
  SOURCES
  base_color.cc
  DEPENDS
  core
  device
  LINK
  Imath::Imath)
