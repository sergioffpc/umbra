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
  contract::film
  contract::metric
  contract::product
  contract::stage_identity)
