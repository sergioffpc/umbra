# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_base_core_tests
  SOURCES
  build_test.cc
  lazy_format_test.cc
  safety_test.cc
  version_test.cc
  DEPENDS
  base::core)
target_compile_definitions(umbra_base_core_tests PRIVATE
                           UMBRA_EXPECTED_VERSION="${PROJECT_VERSION}")
