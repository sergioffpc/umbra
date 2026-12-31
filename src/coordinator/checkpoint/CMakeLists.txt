# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  coordinator/checkpoint
  SOURCES
  checkpoint_file.cc
  resume.cc
  DEPENDS
  base::bridge::oiio
  base::core
  base::math
  base::quantity
  shared::film
  shared::metric
  shared::product
  shared::stage_identity)
