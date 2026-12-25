# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  base/quantity
  SOURCES
  apportion.cc
  quantity_format.cc
  time_code.cc
  DEPENDS
  base::core)
