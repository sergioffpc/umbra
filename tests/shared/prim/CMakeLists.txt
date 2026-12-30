# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_shared_prim_tests
  SOURCES
  change_set_test.cc
  DEPENDS
  shared::prim)
