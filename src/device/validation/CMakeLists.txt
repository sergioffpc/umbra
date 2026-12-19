# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  device/validation
  SOURCES
  change_set_check.cc
  check_prototype.cc
  check_replaced_prims.cc
  check_state.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  contract::prim
  device::memory)
