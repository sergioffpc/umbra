# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_contract_metric_tests
  SOURCES
  device_kind_test.cc
  hints_test.cc
  peak_rss_test.cc
  report_json_test.cc
  DEPENDS
  base::bridge::json
  base::core
  base::identity
  base::machine
  base::quantity
  contract::metric)
