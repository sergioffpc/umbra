# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  coordinator/directory
  SOURCES
  frames.cc
  product_frames.cc
  run_directory.cc
  DEPENDS
  base::core
  base::quantity
  contract::product)
