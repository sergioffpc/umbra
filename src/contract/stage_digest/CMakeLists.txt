# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/stage_digest
  SOURCES
  stage_digest.cc
  DEPENDS
  base::bridge::ocio
  base::bridge::oiio
  base::core
  contract::stage_identity)
