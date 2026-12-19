# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/provenance
  SOURCES
  stage_identity.cc
  DEPENDS
  base::bridge::ocio
  base::bridge::oiio
  base::core)
