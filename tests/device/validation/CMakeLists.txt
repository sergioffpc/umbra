# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_device_validation_tests
  SOURCES
  change_set_check_test.cc
  DEPENDS
  base::core
  base::diagnostic
  base::math
  base::quantity
  contract::prim
  device::validation)
target_link_libraries(umbra_device_validation_tests PRIVATE
                      umbra_base_diagnostic_test_support)
