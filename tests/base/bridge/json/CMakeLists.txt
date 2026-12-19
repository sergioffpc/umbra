# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The nlohmann/json bridge's tests: JSON parsed into umbra's value, and
# written back.

umbra_add_test(
  umbra_base_bridge_json_tests
  SOURCES
  json_test.cc
  DEPENDS
  base::bridge::json
  base::core)
