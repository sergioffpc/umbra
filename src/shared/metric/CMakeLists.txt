# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  shared/metric
  SOURCES
  commit_figures.cc
  device_hints.cc
  hints.cc
  peak_rss.cc
  report_json.cc
  DEPENDS
  base::bridge::json
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity
  shared::pass)
