# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

umbra_add_test(
  umbra_base_identity_tests
  SOURCES
  identity_test.cc
  network_test.cc
  DEPENDS
  base::identity)
