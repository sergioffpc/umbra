# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_module(
  contract/metric
  SOURCES
  hints.cc
  peak_rss.cc
  report_json.cc
  DEPENDS
  base::bridge::json
  base::core
  base::diagnostic
  base::identity
  base::machine
  base::quantity)
