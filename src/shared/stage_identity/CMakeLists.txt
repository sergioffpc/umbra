# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  shared/stage_identity
  SOURCES
  stage_identity.cc
  DEPENDS
  base::core)
