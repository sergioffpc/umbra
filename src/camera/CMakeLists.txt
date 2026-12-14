# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  camera
  SOURCES
  camera_rays.cc
  DEPENDS
  core
  device
  math)
