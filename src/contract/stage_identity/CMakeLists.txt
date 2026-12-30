# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/stage_identity
  SOURCES
  stage_identity.cc
  DEPENDS
  base::core)
