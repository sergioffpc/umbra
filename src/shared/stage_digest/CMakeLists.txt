# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  shared/stage_digest
  SOURCES
  stage_digest.cc
  DEPENDS
  base::bridge::ocio
  base::bridge::oiio
  base::core
  shared::stage_identity)
