# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  base/diagnostic
  SOURCES
  log.cc
  number_format.cc
  progress.cc
  word_list.cc
  DEPENDS
  base::core
  base::quantity)
